// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Windows backend: Win32 windows + WebView2. WebView2 is Chromium, so the DevTools Protocol is native. The
// engine starts WebView2 with an internal --remote-debugging-port and serves its own endpoint in front of it:
//
//   - every CDP message is passed through untouched, except the few that need the engine:
//       Target.createTarget / closeTarget / activateTarget  (WebView2 cannot open windows by itself)
//       Anoa.getDownloads, Browser.close
//   - target infos are annotated with anoa's tab registry (anoaTabId, anoaTabName, anoaActive)
//   - /json/*, /mcp and /setup are served here, so the agent CLI and MCP work unchanged.

#include "../net.hpp"   // winsock2 before windows.h

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <set>
#include <thread>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"

#include "../agent/agent_script.hpp"
#include "../agent/transport.hpp"
#include "../browser.hpp"
#include "../js.hpp"
#include "../launch.hpp"
#include "../mcp/mcp.hpp"
#include "../view_html.hpp"
#include "../ws.hpp"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

const int kBar = 36;
const UINT WM_RUN = WM_APP + 1;   // lParam: std::function<void()>* to run on the UI thread

std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
std::string narrow(const wchar_t* w) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n ? n - 1 : 0, '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// ---------------- state ----------------

struct WinTab {
    HWND hwnd = nullptr, edit = nullptr;
    ComPtr<ICoreWebView2Controller> ctl;
    ComPtr<ICoreWebView2> wv;
    std::string targetId;
    std::string emuScript;   // Page.addScriptToEvaluateOnNewDocument id of the page-side emulation shim
    ComPtr<ICoreWebView2ScriptDialogOpeningEventArgs> dialog;   // held for a DevTools client to answer
    ComPtr<ICoreWebView2Deferral> dialogDeferral;
};

struct Meta { std::string tabId, name; bool loading = false; };   // loading: a navigation is in flight (wait --load)

HWND gMsgWnd;
ComPtr<ICoreWebView2Environment> gEnv;
std::vector<std::unique_ptr<WinTab>> gTabs;   // UI thread only

std::mutex gMu;                          // guards everything below (read from proxy threads)
std::map<std::string, Meta> gMeta;       // targetId -> registry entry (tabs we made and popups we saw)
std::string gActive;                     // targetId of the active tab
std::map<std::string, int> gPageClients; // targetId -> client sessions that sent Page.enable (they handle dialogs)
int gTabSeq = 0;
int gInternalPort = 0, gPort = -1;
std::string gUpstreamBrowserPath;        // /devtools/browser/<id> of WebView2's own endpoint
std::wstring gDataDir;

void uiPost(std::function<void()> fn) { PostMessageW(gMsgWnd, WM_RUN, 0, (LPARAM) new std::function<void()>(std::move(fn))); }

/// Run on the UI thread and wait for the value `fn` passes to its callback (call from a non-UI thread).
template <class T>
T uiAwait(std::function<void(std::function<void(T)>)> fn, T fallback, int timeoutMs) {
    auto p = std::make_shared<std::promise<T>>();
    auto f = p->get_future();
    auto once = std::make_shared<std::once_flag>();
    uiPost([fn, p, once] { fn([p, once](T v) { std::call_once(*once, [&] { p->set_value(v); }); }); });
    return f.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::ready ? f.get() : fallback;
}

Meta& metaFor(const std::string& targetId) {   // gMu held
    auto& m = gMeta[targetId];
    if (m.tabId.empty()) m.tabId = "t" + std::to_string(++gTabSeq);
    if (gActive.empty()) gActive = targetId;
    return m;
}

void refreshTargetIds();

/// Add anoa's registry fields to a page target info (in place).
void annotate(json& ti) {
    if (!ti.is_object() || ti.value("type", "") != "page") return;
    std::string id = ti.contains("targetId") ? ti.value("targetId", "") : ti.value("id", "");
    if (id.empty()) return;
    bool known;
    { std::lock_guard<std::mutex> lk(gMu); known = gMeta.count(id) > 0; }
    // A cross-site navigation can give a tab a new target id; re-ask our tabs before calling it a new one.
    if (!known) refreshTargetIds();
    std::lock_guard<std::mutex> lk(gMu);
    auto& m = metaFor(id);
    ti["anoaTabId"] = m.tabId;
    ti["anoaActive"] = gActive == id;
    ti["anoaLoading"] = m.loading;
    if (!m.name.empty()) ti["anoaTabName"] = m.name;
}

/// Chromium lists the newest target first; anoa lists tabs in the order they were opened (t1, t2, …).
void sortByTab(json& list) {
    if (!list.is_array()) return;
    auto num = [](const json& t) { auto id = t.value("anoaTabId", ""); return id.size() > 1 ? atoi(id.c_str() + 1) : 1 << 30; };
    std::stable_sort(list.begin(), list.end(), [&](const json& a, const json& b) { return num(a) < num(b); });
}

WinTab* tabByTarget(const std::string& id) {
    for (auto& t : gTabs) if (t->targetId == id) return t.get();
    return nullptr;
}

template <class T> T uiAwait(std::function<void(std::function<void(T)>)> fn, T fallback, int timeoutMs);

/// Ask every tab for its current target id and carry its registry entry over when it changed.
void refreshTargetIds() {
    uiAwait<bool>([](std::function<void(bool)> done) {
        auto left = std::make_shared<int>(0);
        for (auto& t : gTabs) if (t->wv) ++*left;
        if (*left == 0) return done(true);
        for (auto& tp : gTabs) {
            WinTab* t = tp.get();
            if (!t->wv) continue;
            t->wv->CallDevToolsProtocolMethod(L"Target.getTargetInfo", L"{}", Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
                [t, left, done](HRESULT, LPCWSTR result) -> HRESULT {
                    auto j = json::parse(narrow(result), nullptr, false);
                    std::string now = j.is_object() && j.contains("targetInfo") ? j["targetInfo"].value("targetId", "") : "";
                    if (!now.empty() && now != t->targetId) {
                        std::lock_guard<std::mutex> lk(gMu);
                        auto it = gMeta.find(t->targetId);
                        if (it != gMeta.end()) { gMeta[now] = it->second; gMeta.erase(it); }
                        if (gActive == t->targetId) gActive = now;
                        t->targetId = now;
                    }
                    if (--*left == 0) done(true);
                    return S_OK;
                }).Get());
        }
    }, false, 5000);
}

void layout(WinTab* t) {
    RECT r;
    GetClientRect(t->hwnd, &r);
    if (t->edit) MoveWindow(t->edit, 8, 6, r.right - 16, kBar - 12, TRUE);
    if (t->ctl) { RECT b = r; b.top = t->edit ? kBar : 0; t->ctl->put_Bounds(b); }
}

LRESULT CALLBACK editProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    auto* t = (WinTab*)GetWindowLongPtrW(GetParent(h), GWLP_USERDATA);
    if (msg == WM_KEYDOWN && wp == VK_RETURN && t && t->wv) {
        wchar_t buf[4096];
        GetWindowTextW(h, buf, 4096);
        auto u = widen(normalizeURL(narrow(buf)));
        if (!u.empty()) t->wv->Navigate(u.c_str());
        return 0;
    }
    if (msg == WM_CHAR && wp == VK_RETURN) return 0;
    return CallWindowProcW((WNDPROC)GetPropW(h, L"orig"), h, msg, wp, lp);
}

void closed(WinTab* t) {
    {
        std::lock_guard<std::mutex> lk(gMu);
        gMeta.erase(t->targetId);
        if (gActive == t->targetId) {
            gActive.clear();
            for (auto& o : gTabs) if (o.get() != t && !o->targetId.empty()) gActive = o->targetId;
        }
    }
    if (t->ctl) t->ctl->Close();
    std::erase_if(gTabs, [t](auto& p) { return p.get() == t; });
    if (gTabs.empty() && gPort < 0) PostQuitMessage(0);
}

LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    auto* t = (WinTab*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_SIZE: if (t) layout(t); return 0;
    case WM_ACTIVATE:
        if (t && LOWORD(wp) != WA_INACTIVE && !t->targetId.empty()) { std::lock_guard<std::mutex> lk(gMu); gActive = t->targetId; }
        break;
    case WM_DESTROY: if (t) closed(t); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK msgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_RUN) {
        std::unique_ptr<std::function<void()>> fn((std::function<void()>*)lp);
        (*fn)();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------- downloads & dialogs ----------------

void wireDownloads(WinTab* t) {
    ComPtr<ICoreWebView2_4> wv4;
    if (FAILED(t->wv.As(&wv4))) return;
    EventRegistrationToken tok;
    wv4->add_DownloadStarting(Callback<ICoreWebView2DownloadStartingEventHandler>([](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* a) -> HRESULT {
        ComPtr<ICoreWebView2DownloadOperation> op;
        a->get_DownloadOperation(&op);
        LPWSTR uri = nullptr, path = nullptr;
        op->get_Uri(&uri);
        a->get_ResultFilePath(&path);
        std::string url = narrow(uri), suggested = narrow(path);
        CoTaskMemFree(uri);
        CoTaskMemFree(path);
        suggested = suggested.substr(suggested.find_last_of("\\/") + 1);
        std::string dest, guid;
        {
            std::lock_guard<std::mutex> lk(gMu);
            dest = gBrowser.downloadPath(suggested);
            Download d;
            d.url = url;
            d.suggested = suggested;
            d.path = dest;
            d.handle = op.Get();
            guid = d.guid;
            gBrowser.downloads.push_back(d);
        }
        CreateDirectoryW(widen(dest.substr(0, dest.find_last_of("\\/"))).c_str(), nullptr);
        a->put_ResultFilePath(widen(dest).c_str());
        a->put_Handled(TRUE);   // no download UI
        EventRegistrationToken t1, t2;
        op->add_BytesReceivedChanged(Callback<ICoreWebView2BytesReceivedChangedEventHandler>([guid](ICoreWebView2DownloadOperation* op, IUnknown*) -> HRESULT {
            INT64 got = 0, total = 0;
            op->get_BytesReceived(&got);
            op->get_TotalBytesToReceive(&total);
            std::lock_guard<std::mutex> lk(gMu);
            for (auto& d : gBrowser.downloads) if (d.guid == guid) { d.received = (double)got; d.total = (double)total; }
            return S_OK;
        }).Get(), &t1);
        op->add_StateChanged(Callback<ICoreWebView2StateChangedEventHandler>([guid](ICoreWebView2DownloadOperation* op, IUnknown*) -> HRESULT {
            COREWEBVIEW2_DOWNLOAD_STATE st;
            op->get_State(&st);
            INT64 got = 0;
            op->get_BytesReceived(&got);
            std::lock_guard<std::mutex> lk(gMu);
            for (auto& d : gBrowser.downloads) {
                if (d.guid != guid) continue;
                d.received = (double)got;
                if (st == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
                    d.state = "completed";
                    if (d.total <= 0) d.total = d.received;
                    d.handle = nullptr;
                } else if (st == COREWEBVIEW2_DOWNLOAD_STATE_INTERRUPTED) {
                    COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON why;
                    op->get_InterruptReason(&why);
                    d.state = why == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_USER_CANCELED ? "cancelled" : "interrupted";
                    d.handle = nullptr;
                }
            }
            return S_OK;
        }).Get(), &t2);
        return S_OK;
    }).Get(), &tok);
}

/// No window can show a dialog headlessly, and an agent command never answers one: confirm is accepted, prompt gets
/// its default. A DevTools client that enabled the Page domain still handles dialogs itself.
void wireDialogs(WinTab* t) {
    ComPtr<ICoreWebView2Settings> s;
    t->wv->get_Settings(&s);
    s->put_AreDefaultScriptDialogsEnabled(FALSE);
    EventRegistrationToken tok;
    t->wv->add_ScriptDialogOpening(Callback<ICoreWebView2ScriptDialogOpeningEventHandler>([t](ICoreWebView2*, ICoreWebView2ScriptDialogOpeningEventArgs* a) -> HRESULT {
        bool handled;
        { std::lock_guard<std::mutex> lk(gMu); handled = gPageClients[t->targetId] > 0; }
        if (handled) {   // a DevTools client (Puppeteer, Playwright) answers with Page.handleJavaScriptDialog
            t->dialog = a;
            a->GetDeferral(&t->dialogDeferral);
            return S_OK;
        }
        COREWEBVIEW2_SCRIPT_DIALOG_KIND kind;
        a->get_Kind(&kind);
        if (kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT) {
            LPWSTR def = nullptr;
            a->get_DefaultText(&def);
            a->put_ResultText(def ? def : L"");
            CoTaskMemFree(def);
        }
        if (kind != COREWEBVIEW2_SCRIPT_DIALOG_KIND_ALERT) a->Accept();
        return S_OK;
    }).Get(), &tok);
}

// ---------------- tabs ----------------

struct NewTab {
    std::string url = "about:blank", name, profile;
    bool background = false, inPrivate = false;
    ComPtr<ICoreWebView2NewWindowRequestedEventArgs> popup;   // window.open: the new view goes to the opener
    ComPtr<ICoreWebView2Deferral> deferral;
};

void createTab(NewTab req, std::function<void(std::string)> done);

void onController(WinTab* t, NewTab req, std::function<void(std::string)> done, ICoreWebView2Controller* c) {
    if (!c) return done("");
    t->ctl = c;
    t->ctl->get_CoreWebView2(&t->wv);
    // The agent helper from the first byte, so `console`/`errors`/`network` cover the page's own load (as on
    // macOS and Linux, where Tab::allScripts carries it).
    t->wv->AddScriptToExecuteOnDocumentCreated(widen(kAgentScript).c_str(), nullptr);
    t->ctl->put_IsVisible(TRUE);
    layout(t);
    EventRegistrationToken tok;
    t->wv->add_SourceChanged(Callback<ICoreWebView2SourceChangedEventHandler>([t](ICoreWebView2* v, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
        LPWSTR src = nullptr;
        v->get_Source(&src);
        if (t->edit && GetFocus() != t->edit) SetWindowTextW(t->edit, src && wcscmp(src, L"about:blank") ? src : L"");
        CoTaskMemFree(src);
        return S_OK;
    }).Get(), &tok);
    t->wv->add_DocumentTitleChanged(Callback<ICoreWebView2DocumentTitleChangedEventHandler>([t](ICoreWebView2* v, IUnknown*) -> HRESULT {
        LPWSTR title = nullptr;
        v->get_DocumentTitle(&title);
        SetWindowTextW(t->hwnd, title && *title ? title : L"anoa");
        CoTaskMemFree(title);
        return S_OK;
    }).Get(), &tok);
    // A navigation is in flight from its start to its end, before the page itself can tell (`wait --load`).
    auto setLoading = [t](bool on) {
        if (t->targetId.empty()) return;
        std::lock_guard<std::mutex> lk(gMu);
        metaFor(t->targetId).loading = on;
    };
    t->wv->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>([setLoading](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*) -> HRESULT {
        setLoading(true);
        return S_OK;
    }).Get(), &tok);
    t->wv->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>([setLoading](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
        setLoading(false);
        return S_OK;
    }).Get(), &tok);
    t->wv->add_WindowCloseRequested(Callback<ICoreWebView2WindowCloseRequestedEventHandler>([t](ICoreWebView2*, IUnknown*) -> HRESULT {
        DestroyWindow(t->hwnd);
        return S_OK;
    }).Get(), &tok);
    // window.open becomes one of our tabs: in the background, and hidden when headless.
    t->wv->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) -> HRESULT {
        NewTab p;
        p.background = true;
        p.popup = a;
        a->GetDeferral(&p.deferral);
        createTab(p, [](std::string) {});
        return S_OK;
    }).Get(), &tok);
    // Geolocation is answered from `set geo` / Emulation.setGeolocationOverride; a permission prompt nobody can
    // see would leave getCurrentPosition pending forever.
    t->wv->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* a) -> HRESULT {
        COREWEBVIEW2_PERMISSION_KIND kind;
        a->get_PermissionKind(&kind);
        if (kind == COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION) a->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
        return S_OK;
    }).Get(), &tok);
    wireDownloads(t);
    wireDialogs(t);

    if (req.popup) {
        req.popup->put_NewWindow(t->wv.Get());
        req.deferral->Complete();
    } else {
        t->wv->Navigate(widen(req.url).c_str());
    }
    // The tab's Chromium target id is how CDP clients name it.
    t->wv->CallDevToolsProtocolMethod(L"Target.getTargetInfo", L"{}", Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
        [t, req, done](HRESULT, LPCWSTR result) -> HRESULT {
            auto j = json::parse(narrow(result), nullptr, false);
            t->targetId = j.is_object() && j.contains("targetInfo") ? j["targetInfo"].value("targetId", "") : "";
            {
                std::lock_guard<std::mutex> lk(gMu);
                auto& m = metaFor(t->targetId);
                m.name = req.name;
                if (!req.background) gActive = t->targetId;
            }
            done(t->targetId);
            return S_OK;
        }).Get());
}

void createTab(NewTab req, std::function<void(std::string)> done) {
    // --profile / --ephemeral are every tab's default (a popup also has to be in its opener's profile).
    if (req.profile.empty() && !req.inPrivate) {
        req.profile = gLaunch.profile;
        req.inPrivate = gLaunch.ephemeral;
    }
    auto* t = new WinTab;
    gTabs.emplace_back(t);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    // --width/--height are the page's size, as in v1: grow the window by its frame and title bar.
    RECT frame{0, 0, gLaunch.width, gLaunch.height + (gBrowser.headless ? 0 : kBar)};
    AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
    t->hwnd = CreateWindowW(L"anoa", L"anoa", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left, frame.bottom - frame.top,
                            nullptr, nullptr, inst, nullptr);
    SetWindowLongPtrW(t->hwnd, GWLP_USERDATA, (LONG_PTR)t);
    if (!gBrowser.headless) {
        t->edit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 0, 0, t->hwnd, nullptr, inst, nullptr);
        SendMessageW(t->edit, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
        SetPropW(t->edit, L"orig", (HANDLE)SetWindowLongPtrW(t->edit, GWLP_WNDPROC, (LONG_PTR)editProc));
        ShowWindow(t->hwnd, req.background ? SW_SHOWNOACTIVATE : SW_SHOW);
    }
    layout(t);
    auto handler = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([t, req, done](HRESULT, ICoreWebView2Controller* c) -> HRESULT {
        onController(t, req, done, c);
        return S_OK;
    });
    ComPtr<ICoreWebView2Environment10> env10;
    if ((req.inPrivate || !req.profile.empty()) && SUCCEEDED(gEnv.As(&env10))) {
        ComPtr<ICoreWebView2ControllerOptions> opts;
        env10->CreateCoreWebView2ControllerOptions(&opts);
        if (req.inPrivate) opts->put_IsInPrivateModeEnabled(TRUE);
        if (!req.profile.empty()) opts->put_ProfileName(widen(req.profile).c_str());
        env10->CreateCoreWebView2ControllerWithOptions(t->hwnd, opts.Get(), handler.Get());
    } else {
        gEnv->CreateCoreWebView2Controller(t->hwnd, handler.Get());
    }
}

// ---------------- HTTP ----------------

struct Conn {
    sock_t fd;
    std::mutex wmu;
    bool send(const std::string& d) { std::lock_guard<std::mutex> lk(wmu); return netSendAll(fd, d); }
    void frame(const std::string& text) { send(ws::frame(0x1, text, false)); }
};

void respond(Conn& c, int code, const std::string& body, const std::string& type = "application/json; charset=UTF-8", const std::string& extra = "") {
    const char* reason = code == 200 ? "OK" : code == 202 ? "Accepted" : code == 302 ? "Found" : code == 401 ? "Unauthorized" : code == 403 ? "Forbidden"
                       : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : code == 410 ? "Gone" : "Internal Server Error";
    c.send("HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\n" + extra + "Connection: close\r\n\r\n" + body);
}

// ---- handoff (anoa): the agent asks a person, through every viewer of a tab, and waits for Done ----
struct Handoff { int id = 0; std::string message; bool active = false, done = false; };
std::mutex gHandoffMu;
std::map<std::string, Handoff> gHandoff;   // targetId -> the request (gHandoffMu)
// Every proxied client registers how to deliver an event about a target to itself (gHandoffMu).
std::map<int, std::function<void(const std::string& target, const std::string& method, const json& params)>> gHandoffListeners;
int gHandoffSeq = 0, gListenerSeq = 0;

void handoffBroadcast(const std::string& target, const std::string& method, const json& params) {   // gHandoffMu held
    for (auto& [_, deliver] : gHandoffListeners) deliver(target, method, params);
}

/// GET from WebView2's own endpoint.
std::string upstreamGet(const std::string& path) {
    sock_t fd = netConnect("127.0.0.1", gInternalPort);
    if (fd == kBadSock) return "";
    netSendAll(fd, "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    // Chromium's DevTools server may keep the connection open: stop at Content-Length, never wait forever.
    std::string all;
    char buf[65536];
    size_t want = std::string::npos;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
        auto at = all.find("\r\n\r\n");
        if (at != std::string::npos && want == std::string::npos) {
            std::string head = all.substr(0, at);
            for (auto& ch : head) ch = (char)tolower(ch);
            auto cl = head.find("content-length:");
            want = cl == std::string::npos ? std::string::npos - 1 : at + 4 + strtoul(head.c_str() + cl + 15, nullptr, 10);
        }
        if (want != std::string::npos && want != std::string::npos - 1 && all.size() >= want) break;
        int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        pollfd p{fd, POLLIN, 0};
        if (left <= 0 || netPoll(&p, 1, left) <= 0) break;
        int n = (int)::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        all.append(buf, n);
    }
    netClose(fd);
    auto at = all.find("\r\n\r\n");
    return at == std::string::npos ? "" : all.substr(at + 4, want != std::string::npos && want != std::string::npos - 1 ? want - at - 4 : std::string::npos);
}

json targetList(const std::string& host) {
    auto list = json::parse(upstreamGet("/json/list"), nullptr, false);
    json out = json::array();
    if (!list.is_array()) return out;
    for (auto& t : list) {
        if (t.value("type", "") != "page") continue;
        annotate(t);
        t["webSocketDebuggerUrl"] = "ws://" + host + "/devtools/page/" + t.value("id", "");
        t["devtoolsFrontendUrl"] = "";
        out.push_back(t);
    }
    sortByTab(out);
    return out;
}

std::string newTargetBlocking(NewTab req) {
    return uiAwait<std::string>([req](std::function<void(std::string)> done) { createTab(req, done); }, "", 30000);
}

bool closeTargetBlocking(const std::string& id) {
    return uiAwait<bool>([id](std::function<void(bool)> done) {
        WinTab* t = tabByTarget(id);
        if (t) DestroyWindow(t->hwnd);
        done(t != nullptr);
    }, false, 30000);
}

void activate(const std::string& id) {
    { std::lock_guard<std::mutex> lk(gMu); gActive = id; }
    uiPost([id] {
        WinTab* t = tabByTarget(id);
        if (t && !gBrowser.headless) SetForegroundWindow(t->hwnd);
    });
}

// ---------------- CDP proxy ----------------

/// Overrides that must outlive the client that set them (an agent command is a process per call, and Chromium
/// clears a session's overrides when it detaches). They go through the tab's own host session instead.
bool persistent(const std::string& m) {
    return m == "Emulation.setDeviceMetricsOverride" || m == "Emulation.clearDeviceMetricsOverride" || m == "Emulation.setEmulatedMedia" ||
           m == "Emulation.setGeolocationOverride" || m == "Emulation.clearGeolocationOverride" || m == "Emulation.setUserAgentOverride" ||
           m == "Network.emulateNetworkConditions" || m == "Network.setExtraHTTPHeaders" || m == "Emulation.setTouchEmulationEnabled";
}

/// navigator.onLine follows the page-side shim (as on macOS/Linux); the network itself is cut by the host session.
void applyOfflineShim(const std::string& targetId, bool offline) {
    uiPost([targetId, offline] {
        WinTab* t = tabByTarget(targetId);
        if (!t || !t->wv) return;
        std::string js = emulationJS(json{{"offline", offline}}.dump());
        if (!t->emuScript.empty())
            t->wv->CallDevToolsProtocolMethod(L"Page.removeScriptToEvaluateOnNewDocument", widen(json{{"identifier", t->emuScript}}.dump()).c_str(), nullptr);
        t->emuScript.clear();
        t->wv->CallDevToolsProtocolMethod(L"Page.addScriptToEvaluateOnNewDocument", widen(json{{"source", js}}.dump()).c_str(),
            Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>([t](HRESULT, LPCWSTR r) -> HRESULT {
                auto j = json::parse(narrow(r), nullptr, false);
                if (j.is_object()) t->emuScript = j.value("identifier", "");
                return S_OK;
            }).Get());
        t->wv->CallDevToolsProtocolMethod(L"Runtime.evaluate", widen(json{{"expression", js}}.dump()).c_str(), nullptr);
    });
}

/// CallDevToolsProtocolMethod on the tab's WebView2: a session that lives as long as the tab. Null when not ours.
json hostCall(const std::string& targetId, const std::string& method, const json& params) {
    return uiAwait<json>([targetId, method, params](std::function<void(json)> done) {
        WinTab* t = tabByTarget(targetId);
        if (!t || !t->wv) return done(nullptr);
        if (method == "Network.emulateNetworkConditions" || method == "Network.setExtraHTTPHeaders")
            t->wv->CallDevToolsProtocolMethod(L"Network.enable", L"{}", nullptr);
        // Current Chromium drives navigator.onLine from overrideNetworkState, not emulateNetworkConditions.
        if (method == "Network.emulateNetworkConditions")
            t->wv->CallDevToolsProtocolMethod(L"Network.overrideNetworkState", widen(json{{"offline", params.value("offline", false)},
                {"latency", params.value("latency", 0)}, {"downloadThroughput", params.value("downloadThroughput", -1)},
                {"uploadThroughput", params.value("uploadThroughput", -1)}}.dump()).c_str(), nullptr);
        t->wv->CallDevToolsProtocolMethod(widen(method).c_str(), widen(params.dump()).c_str(),
            Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>([done](HRESULT hr, LPCWSTR result) -> HRESULT {
                auto j = json::parse(narrow(result), nullptr, false);
                done(SUCCEEDED(hr) ? (j.is_object() ? j : json::object()) : json{{"__error", j.is_object() ? j.value("message", "failed") : narrow(result)}});
                return S_OK;
            }).Get());
    }, nullptr, 30000);
}

/// One client connection relayed to WebView2's endpoint, with the engine-owned methods answered here.
void proxy(std::shared_ptr<Conn> c, std::string buf, const std::string& upstreamPath, bool browserLevel) {
    WsClient up;
    std::string why;
    if (!up.connect("127.0.0.1", gInternalPort, upstreamPath, "", &why)) { netClose(c->fd); return; }
    std::mutex pmu;
    std::map<std::string, std::string> pending;   // request id -> method whose reply gets annotated
    std::map<std::string, std::string> attachFor; // Target.attachToTarget request id -> targetId
    std::map<std::string, std::string> sessTarget; // sessionId -> targetId
    std::string pageTarget = browserLevel ? "" : upstreamPath.substr(upstreamPath.rfind('/') + 1);
    std::set<std::string> pageEnabled;   // targets this client enabled the Page domain on

    // Handoff events reach this client: on its page connection, or on each session it has on the target.
    int listenerId;
    {
        std::lock_guard<std::mutex> lk(gHandoffMu);
        listenerId = ++gListenerSeq;
        gHandoffListeners[listenerId] = [&, c](const std::string& target, const std::string& method, const json& params) {
            if (!browserLevel) { if (pageTarget == target) c->frame(json{{"method", method}, {"params", params}}.dump()); return; }
            std::lock_guard<std::mutex> lk2(pmu);
            for (auto& [sid, tid] : sessTarget)
                if (tid == target) c->frame(json{{"method", method}, {"params", params}, {"sessionId", sid}}.dump());
        };
    }

    std::thread upstream([&] {
        std::string text;
        while (!up.closed()) {
            if (!up.recv(text, 500)) continue;
            auto m = json::parse(text, nullptr, false);
            if (m.is_object()) {
                bool changed = false;
                if (m.contains("id")) {
                    std::string method;
                    {
                        std::lock_guard<std::mutex> lk(pmu);
                        auto it = pending.find(m["id"].dump());
                        if (it != pending.end()) { method = it->second; pending.erase(it); }
                    }
                    {
                        std::lock_guard<std::mutex> lk(pmu);
                        auto it = attachFor.find(m["id"].dump());
                        if (it != attachFor.end()) {
                            if (m.contains("result")) sessTarget[m["result"].value("sessionId", "")] = it->second;
                            attachFor.erase(it);
                        }
                    }
                    if (method == "Target.getTargets" && m.contains("result")) {
                        for (auto& ti : m["result"]["targetInfos"]) annotate(ti);
                        sortByTab(m["result"]["targetInfos"]);
                        changed = true;
                    }
                    if (method == "Target.getTargetInfo" && m.contains("result")) { annotate(m["result"]["targetInfo"]); changed = true; }
                } else if (m.contains("params") && m["params"].is_object() && m["params"].contains("targetInfo")) {
                    if (m.value("method", "") == "Target.attachedToTarget") {
                        std::lock_guard<std::mutex> lk(pmu);
                        sessTarget[m["params"].value("sessionId", "")] = m["params"]["targetInfo"].value("targetId", "");
                    }
                    annotate(m["params"]["targetInfo"]);
                    changed = true;
                }
                if (changed) text = m.dump();
            }
            c->frame(text);
        }
        netShutdown(c->fd);
    });

    std::string frag;
    char tmp[65536];
    bool open = true;
    while (open) {
        ws::parse(buf, frag, [&](int op, std::string payload) {
            if (op == 8) { open = false; return; }
            if (op == 9) { c->send(ws::frame(0xA, payload, false)); return; }
            if (op != 1) return;
            auto m = json::parse(payload, nullptr, false);
            if (!m.is_object()) return;
            std::string method = m.value("method", "");
            json p = m.value("params", json::object());
            auto reply = [&](json result) {
                json r = {{"id", m["id"]}, {"result", result}};
                if (m.contains("sessionId")) r["sessionId"] = m["sessionId"];
                c->frame(r.dump());
            };
            auto replyError = [&](const std::string& msg) {
                json r = {{"id", m["id"]}, {"error", {{"code", -32000}, {"message", msg}}}};
                if (m.contains("sessionId")) r["sessionId"] = m["sessionId"];
                c->frame(r.dump());
            };
            if (method == "Target.createTarget") {
                NewTab req;
                auto u = p.value("url", "");
                req.url = u.empty() ? "about:blank" : normalizeURL(u);
                req.background = p.value("background", false);
                req.name = p.value("anoaName", "");
                req.inPrivate = p.value("anoaIsolated", false);
                req.profile = p.value("anoaProfile", "");
                if (!req.profile.empty() && !validProfileName(req.profile)) return replyError("a profile name is letters, digits, '-', '_' and '.'");
                if (!req.name.empty()) {
                    std::lock_guard<std::mutex> lk(gMu);
                    for (auto& [_, meta] : gMeta)
                        if (meta.name == req.name) return replyError("the name " + req.name + " is already in use");
                }
                std::string id = newTargetBlocking(req);
                return id.empty() ? replyError("could not open a tab") : reply({{"targetId", id}});
            }
            if (method == "Target.closeTarget" && closeTargetBlocking(p.value("targetId", ""))) return reply({{"success", true}});
            if (method == "Target.activateTarget") activate(p.value("targetId", ""));
            if (method == "Target.attachToTarget") { std::lock_guard<std::mutex> lk(pmu); attachFor[m["id"].dump()] = p.value("targetId", ""); }
            std::string sessTargetId = pageTarget;
            if (m.contains("sessionId")) { std::lock_guard<std::mutex> lk(pmu); sessTargetId = sessTarget[m["sessionId"].get<std::string>()]; }
            if ((method == "Page.enable" || method == "Page.disable") && !sessTargetId.empty()) {
                std::lock_guard<std::mutex> lk(gMu);
                bool on = method == "Page.enable";
                if (on && pageEnabled.insert(sessTargetId).second) gPageClients[sessTargetId]++;
                if (!on && pageEnabled.erase(sessTargetId)) gPageClients[sessTargetId]--;
            }
            if (method == "Page.handleJavaScriptDialog" && !sessTargetId.empty()) {
                bool accept = p.value("accept", false);
                std::string text = p.value("promptText", "");
                bool answered = uiAwait<bool>([sessTargetId, accept, text](std::function<void(bool)> done) {
                    WinTab* t = tabByTarget(sessTargetId);
                    if (!t || !t->dialog) return done(false);
                    if (accept) {
                        COREWEBVIEW2_SCRIPT_DIALOG_KIND kind;
                        t->dialog->get_Kind(&kind);
                        if (kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT) t->dialog->put_ResultText(widen(text).c_str());
                        t->dialog->Accept();
                    }
                    t->dialogDeferral->Complete();
                    t->dialog.Reset();
                    t->dialogDeferral.Reset();
                    done(true);
                }, false, 10000);
                if (answered) return reply(json::object());
            }
            if (persistent(method)) {
                std::string target = pageTarget;
                if (m.contains("sessionId")) { std::lock_guard<std::mutex> lk(pmu); target = sessTarget[m["sessionId"].get<std::string>()]; }
                if (!target.empty()) {
                    json r = hostCall(target, method, p);
                    if (method == "Network.emulateNetworkConditions" && r.is_object()) applyOfflineShim(target, p.value("offline", false));
                    if (r.is_object()) return r.contains("__error") ? replyError(r["__error"].get<std::string>()) : reply(r);
                }
            }
            if (method == "Anoa.getDownloads") {
                json list = json::array();
                std::lock_guard<std::mutex> lk(gMu);
                for (auto& d : gBrowser.downloads)
                    list.push_back({{"guid", d.guid}, {"url", d.url}, {"path", d.path}, {"state", d.state}, {"received", d.received}, {"total", d.total}});
                return reply({{"downloads", list}});
            }
            if (method == "Browser.close") { reply(json::object()); uiPost([] { PostQuitMessage(0); }); return; }
            if (startsWith(method, "Anoa.handoff") || method == "Anoa.getHandoff") {
                if (sessTargetId.empty()) return replyError("handoff needs a page target");
                std::lock_guard<std::mutex> lk(gHandoffMu);
                auto& h = gHandoff[sessTargetId];
                if (method == "Anoa.handoff") {
                    if (h.active) handoffBroadcast(sessTargetId, "Anoa.handoffEnded", {{"id", h.id}, {"reason", "replaced"}});
                    h = {++gHandoffSeq, p.value("message", ""), true, false};
                    handoffBroadcast(sessTargetId, "Anoa.handoffRequested", {{"id", h.id}, {"message", h.message}});
                    return reply({{"id", h.id}});
                }
                if (method == "Anoa.getHandoff") return reply({{"active", h.active}, {"id", h.id}, {"message", h.message}});
                if (method == "Anoa.handoffState")
                    return reply({{"done", h.id == p.value("id", -1) && h.done}, {"active", h.id == p.value("id", -1) && h.active}});
                if (method == "Anoa.handoffDone" || method == "Anoa.handoffCancel") {
                    if (!h.active || h.id != p.value("id", -1)) return replyError("no such handoff in progress");
                    h.active = false;
                    h.done = method == "Anoa.handoffDone";
                    handoffBroadcast(sessTargetId, "Anoa.handoffEnded", {{"id", h.id}, {"reason", h.done ? "done" : p.value("reason", "cancelled")}});
                    return reply(json::object());
                }
                return replyError("unknown handoff method");
            }
            if (method == "Target.getTargets" || method == "Target.getTargetInfo") {
                std::lock_guard<std::mutex> lk(pmu);
                pending[m["id"].dump()] = method;
            }
            up.send(payload);
        });
        if (!open) break;
        int n = (int)::recv(c->fd, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        buf.append(tmp, n);
    }
    {
        std::lock_guard<std::mutex> lk(gHandoffMu);   // before the maps it reads go away
        gHandoffListeners.erase(listenerId);
    }
    up.close();
    upstream.join();
    {
        std::lock_guard<std::mutex> lk(gMu);
        for (auto& id : pageEnabled) gPageClients[id]--;
    }
    netClose(c->fd);
}

bool isLocalHost(std::string host) {
    if (startsWith(host, "[")) host = host.substr(1, host.find(']') - 1);
    else if (auto i = host.rfind(':'); i != std::string::npos) host = host.substr(0, i);
    if (host == "localhost") return true;
    in_addr a4;
    in6_addr a6;
    return inet_pton(AF_INET, host.c_str(), &a4) == 1 || inet_pton(AF_INET6, host.c_str(), &a6) == 1;
}

std::string mcpWin(const std::string& body, int* status) {
    static McpServer server([](std::string* why) -> std::unique_ptr<AgentTransport> {
        auto t = std::make_unique<WebSocketTransport>();
        if (!t->connect("127.0.0.1", gPort, gBrowser.authToken, why)) return nullptr;
        return t;
    }, "127.0.0.1", gPort, true);
    return server.handle(body, status);
}

void serve(sock_t fd) {
    auto c = std::make_shared<Conn>();
    c->fd = fd;
    std::string buf;
    char tmp[65536];
    size_t end;
    while ((end = buf.find("\r\n\r\n")) == std::string::npos) {
        int n = (int)::recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0 || buf.size() > 65536) { netClose(fd); return; }
        buf.append(tmp, n);
    }
    std::string head = buf.substr(0, end);
    buf.erase(0, end + 4);
    std::map<std::string, std::string> h;
    std::string line0 = head.substr(0, head.find("\r\n"));
    for (size_t pos = head.find("\r\n"); pos != std::string::npos;) {
        size_t next = head.find("\r\n", pos + 2);
        std::string l = head.substr(pos + 2, next == std::string::npos ? std::string::npos : next - pos - 2);
        if (auto i = l.find(':'); i != std::string::npos) {
            std::string k = l.substr(0, i), v = l.substr(i + 1);
            for (auto& ch : k) ch = (char)tolower(ch);
            while (!v.empty() && v.front() == ' ') v.erase(0, 1);
            h[k] = v;
        }
        pos = next;
    }
    auto sp1 = line0.find(' '), sp2 = line0.find(' ', sp1 + 1);
    std::string full = sp1 == std::string::npos ? "/" : line0.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string path = full.substr(0, full.find('?'));
    std::string query = full.find('?') == std::string::npos ? "" : full.substr(full.find('?') + 1);
    std::string host = h.count("host") ? h["host"] : "127.0.0.1";
    auto done = [&] { netClose(fd); };

    if (!isLocalHost(host) && gBrowser.authToken.empty()) { respond(*c, 500, "Host header is specified and is not an IP address or localhost.", "text/plain"); return done(); }
    if (path == "/setup") {
        respond(*c, 200, "<!doctype html><meta charset=utf-8><title>anoa</title><h1>anoa</h1>"
                         "<p>CLI: <code>anoa open example.com --host " + host + "</code></p>"
                         "<p>MCP: POST JSON-RPC to <code>/mcp</code>, or run <code>anoa mcp</code>.</p><p>CDP: <code>/json/version</code>.</p>",
                "text/html; charset=utf-8");
        return done();
    }
    {
        int code;
        std::string body, extra;
        if (v1Render(path, query, code, body, extra)) { respond(*c, code, body, "text/plain; charset=utf-8", extra); return done(); }
    }
    if (!gBrowser.authToken.empty()) {
        if (requestToken(h, query) != gBrowser.authToken) {
            if (path == "/mcp") respond(*c, 401, R"({"jsonrpc":"2.0","id":null,"error":{"code":-32001,"message":"unauthorized"}})");
            else if (path == "/view" || path == "/view/") respond(*c, 401, kViewTokenHtml, "text/html; charset=utf-8");
            else respond(*c, 401, "Unauthorized", "text/plain");
            return done();
        }
    }
    bool originOk = originAllowed(h, host);
    if (path == "/view" || path == "/view/") { respond(*c, 200, viewHtml(), "text/html; charset=utf-8", gBrowser.authToken.empty() ? "" : tokenCookieHeader()); return done(); }
    if (path == "/mcp") {
        if (line0.compare(0, 5, "POST ") != 0) { respond(*c, 405, "POST a JSON-RPC message", "text/plain"); return done(); }
        if (!originOk) { respond(*c, 403, json{{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32001}, {"message", "origin not allowed"}}}}.dump()); return done(); }
        size_t len = h.count("content-length") ? strtoul(h["content-length"].c_str(), nullptr, 10) : 0;
        while (buf.size() < len) {
            int n = (int)::recv(fd, tmp, sizeof tmp, 0);
            if (n <= 0) return done();
            buf.append(tmp, n);
        }
        int status = 200;
        std::string reply = mcpWin(buf.substr(0, len), &status);
        respond(*c, status, reply);
        if (gBrowser.closeAfterReply) uiPost([] { PostQuitMessage(0); });
        return done();
    }
    std::string upgrade = h["upgrade"];
    for (auto& ch : upgrade) ch = (char)tolower(ch);
    if (upgrade == "websocket") {
        if (!originOk) { respond(*c, 403, "Rejected an incoming WebSocket connection from the " + h["origin"] + " origin.", "text/plain"); return done(); }
        bool browserLevel = startsWith(path, "/devtools/browser");
        if (!browserLevel && !startsWith(path, "/devtools/page/")) { respond(*c, 404, "Not found", "text/plain"); return done(); }
        c->send("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + ws::acceptKey(h["sec-websocket-key"]) + "\r\n\r\n");
        return proxy(c, buf, browserLevel ? gUpstreamBrowserPath : path, browserLevel);
    }
    if (path == "/json/version" || path == "/json/version/") {
        auto v = json::parse(upstreamGet("/json/version"), nullptr, false);
        json o = {{"Browser", std::string(kProduct) + "/" + kAppVersion + " (WebView2 " + (v.is_object() ? v.value("Browser", "") : "") + ")"},
                  {"Protocol-Version", "1.3"}, {"User-Agent", v.is_object() ? v.value("User-Agent", "") : ""},
                  {"webSocketDebuggerUrl", "ws://" + host + "/devtools/browser/" + gBrowser.id}, {"anoaPlatform", "windows"}};
        respond(*c, 200, o.dump());
        return done();
    }
    if (path == "/json" || path == "/json/" || path == "/json/list" || path == "/json/list/") { respond(*c, 200, targetList(host).dump()); return done(); }
    if (path == "/json/new") {
        NewTab req;
        std::string u;
        for (size_t i = 0; i < query.size(); i++) {
            if (query[i] == '%' && i + 2 < query.size()) { u += (char)std::stoi(query.substr(i + 1, 2), nullptr, 16); i += 2; }
            else u += query[i];
        }
        req.url = u.empty() ? "about:blank" : normalizeURL(u);
        std::string id = newTargetBlocking(req);
        for (auto& t : targetList(host)) if (t.value("id", "") == id) { respond(*c, 200, t.dump()); return done(); }
        respond(*c, 500, "could not open a tab", "text/plain");
        return done();
    }
    if (startsWith(path, "/json/activate/")) { activate(path.substr(15)); respond(*c, 200, "Target activated", "text/plain"); return done(); }
    if (startsWith(path, "/json/close/")) { closeTargetBlocking(path.substr(12)); respond(*c, 200, "Target is closing", "text/plain"); return done(); }
    respond(*c, 404, "Not found", "text/plain");
    done();
}

/// Chromium writes "<port>\n<browser path>" to DevToolsActivePort in the user data folder.
bool readActivePort() {
    for (int i = 0; i < 600; i++) {
        std::ifstream in(gDataDir + L"\\EBWebView\\DevToolsActivePort");
        std::string port, path;
        if (in && std::getline(in, port) && std::getline(in, path) && !port.empty()) {
            gInternalPort = atoi(port.c_str());
            gUpstreamBrowserPath = path;
            return true;
        }
        Sleep(50);
    }
    return false;
}

}  // namespace

// ---- platform hooks the shared core links against (its emulation path is not used on Windows) ----
namespace platform {
void init() {}
void run() {}
void quit() { PostQuitMessage(0); }
void post(std::function<void()> fn) { uiPost(std::move(fn)); }
void busy(bool) {}
// The shared core's screencast loop is not used on Windows (Chromium casts itself); this only has to link.
void later(int ms, std::function<void()> fn) {
    std::thread([ms, fn = std::move(fn)]() mutable { Sleep(ms); uiPost(std::move(fn)); }).detach();
}
Tab* createTab(BrowserContext*, const std::string&, bool) { return nullptr; }
void* createStore(bool, const std::string&) { return nullptr; }
void destroyStore(void*) {}
void getCookies(BrowserContext*, std::function<void(std::vector<Cookie>)> cb) { cb({}); }
void setCookies(BrowserContext*, const std::vector<Cookie>&, std::function<void()> cb) { cb(); }
void deleteCookies(BrowserContext*, const std::vector<Cookie>&, std::function<void()> cb) { cb(); }
void cancelDownload(void* handle) { ((ICoreWebView2DownloadOperation*)handle)->Cancel(); }
}  // namespace platform

int runWindowsBrowser(const std::string& startURL) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    gPort = gBrowser.port;
    if (gLaunch.ephemeral) {
        // InPrivate keeps cookies and storage off disk, but the browser process still writes its own files to the
        // user data folder: give it a throwaway one.
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        gDataDir = std::wstring(tmp) + L"anoa-" + widen(newId());
    } else if (gLaunch.dataDir.empty()) {
        wchar_t* local = nullptr;
        SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
        gDataDir = std::wstring(local) + L"\\anoa\\v2";
        CoTaskMemFree(local);
    } else {
        gDataDir = widen(gLaunch.dataDir);
    }
    // WebView2 wants an absolute folder whose parent exists; %LOCALAPPDATA%\anoa does not on a first run.
    wchar_t full[MAX_PATH];
    if (GetFullPathNameW(gDataDir.c_str(), MAX_PATH, full, nullptr)) gDataDir = full;
    int made = SHCreateDirectoryExW(nullptr, gDataDir.c_str(), nullptr);
    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS) {
        fprintf(stderr, "anoa: cannot create the data directory %s\n", narrow(gDataDir.c_str()).c_str());
        return 1;
    }
    if (gBrowser.downloadDir.empty()) {
        wchar_t* dl = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &dl))) gBrowser.downloadDir = narrow(dl);
        CoTaskMemFree(dl);
    }

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"anoa";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    WNDCLASSW mc{};
    mc.lpfnWndProc = msgProc;
    mc.hInstance = inst;
    mc.lpszClassName = L"anoa-msg";
    RegisterClassW(&mc);
    gMsgWnd = CreateWindowW(L"anoa-msg", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);

    // Clients talk to our port; WebView2's own DevTools endpoint stays on an internal one.
    sock_t listener = kBadSock;
    if (gPort >= 0) {
        int bound = 0;
        listener = netListen(gPort, &bound, gBrowser.bindAddr);
        if (listener == kBadSock) { fprintf(stderr, "anoa: cannot listen on port %d\n", gPort); return 1; }
        gPort = gBrowser.port = bound;
    }
    // Port 0: Chromium picks one and writes it to DevToolsActivePort (it does not for an explicit port).
    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    std::wstring args = L"--remote-debugging-port=0";
    if (!gLaunch.proxy.empty()) {
        const ProxyUrl& p = gLaunch.proxyUrl;
        std::string host = p.host.find(':') != std::string::npos ? "[" + p.host + "]" : p.host;
        args += L" --proxy-server=" + widen(p.scheme + "://" + host + ":" + std::to_string(p.port));
        std::string bypass;
        for (auto& h : proxyBypassHosts()) bypass += (bypass.empty() ? "" : ";") + h;
        if (!bypass.empty()) args += L" \"--proxy-bypass-list=" + widen(bypass) + L"\"";
    }
    options->put_AdditionalBrowserArguments(args.c_str());

    std::string firstUrl = startURL;
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, gDataDir.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([firstUrl, listener](HRESULT, ICoreWebView2Environment* env) -> HRESULT {
            if (!env) { fprintf(stderr, "anoa: WebView2 Runtime is not available\n"); PostQuitMessage(1); return S_OK; }
            gEnv = env;
            NewTab first;
            first.url = firstUrl;
            createTab(first, [listener](std::string) {
                if (listener == kBadSock) return;
                std::thread([listener] {
                    if (!readActivePort()) { fprintf(stderr, "anoa: WebView2 DevTools endpoint did not come up\n"); return; }
                    // Same line Chrome prints; puppeteer.launch() waits for it. Printed once the first page exists.
                    fprintf(stderr, "\nDevTools listening on ws://127.0.0.1:%d/devtools/browser/%s\n", gPort, gBrowser.id.c_str());
                    printBanner(gBrowser.headless ? "headless" : "windowed");
                    fflush(stderr);
                    for (;;) {
                        sock_t fd = accept(listener, nullptr, nullptr);
                        if (fd == kBadSock) continue;
                        std::thread(serve, fd).detach();
                    }
                }).detach();
            });
            return S_OK;
        }).Get());
    if (FAILED(hr)) { fprintf(stderr, "anoa: WebView2 Runtime is not installed\n"); return 1; }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (gLaunch.ephemeral) {   // best effort: WebView2's processes may still hold files for a moment
        std::error_code ec;
        std::filesystem::remove_all(gDataDir, ec);
    }
    return (int)msg.wParam;
}
