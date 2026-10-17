// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Windows backend: Win32 window + WebView2. WebView2 is Chromium, so the Chrome DevTools Protocol is
// native: we start it with --remote-debugging-port and print the same "DevTools listening" line
// Chrome prints. No protocol emulation is needed here.

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl.h>

#include <fstream>
#include <string>
#include <thread>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

static const int kBar = 36;
static HWND gWnd, gEdit;
static WNDPROC gEditProc;
static ComPtr<ICoreWebView2Controller> gController;
static ComPtr<ICoreWebView2> gView;

static std::wstring normalizeURL(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s.front())) s.erase(0, 1);
    if (s.empty()) return s;
    if (s.find(L"://") != std::wstring::npos || s.rfind(L"about:", 0) == 0 || s.rfind(L"data:", 0) == 0 || s.rfind(L"file:", 0) == 0) return s;
    if (s.find(L' ') == std::wstring::npos && (s.find(L'.') != std::wstring::npos || s.rfind(L"localhost", 0) == 0)) return L"https://" + s;
    std::wstring q;
    for (wchar_t c : s) q += c == L' ' ? L'+' : c;
    return L"https://duckduckgo.com/?q=" + q;
}

static void layout() {
    RECT r;
    GetClientRect(gWnd, &r);
    MoveWindow(gEdit, 8, 6, r.right - 16, kBar - 12, TRUE);
    if (gController) {
        RECT b = r;
        b.top = kBar;
        gController->put_Bounds(b);
    }
}

static LRESULT CALLBACK editProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN && gView) {
        wchar_t buf[4096];
        GetWindowTextW(h, buf, 4096);
        auto u = normalizeURL(buf);
        if (!u.empty()) gView->Navigate(u.c_str());
        return 0;
    }
    if (msg == WM_CHAR && wp == VK_RETURN) return 0;   // no beep
    return CallWindowProcW(gEditProc, h, msg, wp, lp);
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: layout(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/// Chromium writes "<port>\n<browser path>" to DevToolsActivePort in the user data folder.
static void announceDevTools(const std::wstring& dataDir) {
    std::thread([dataDir] {
        std::wstring file = dataDir + L"\\EBWebView\\DevToolsActivePort";
        for (int i = 0; i < 200; i++) {
            std::ifstream in(file);
            std::string port, path;
            if (in && std::getline(in, port) && std::getline(in, path) && !port.empty()) {
                fprintf(stderr, "\nDevTools listening on ws://127.0.0.1:%s%s\n", port.c_str(), path.c_str());
                fflush(stderr);
                return;
            }
            Sleep(50);
        }
        fprintf(stderr, "anoa-engine: DevTools endpoint did not come up\n");
    }).detach();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    // Console output for the DevTools line when started from a terminal / puppeteer.launch().
    // Keep inherited pipes (puppeteer.launch / node spawn); otherwise attach to the parent's console.
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if ((err == nullptr || err == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* f;
        freopen_s(&f, "CONOUT$", "w", stderr);
        freopen_s(&f, "CONOUT$", "w", stdout);
    }

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring url = L"about:blank", dataDir, extra;
    int port = -1;
    bool headless = false;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a.rfind(L"--remote-debugging-port=", 0) == 0) port = _wtoi(a.c_str() + 24);
        else if (a.rfind(L"--remote-allow-origins=", 0) == 0) extra += L" " + a;
        else if (a == L"--headless" || (a.rfind(L"--headless=", 0) == 0 && a != L"--headless=false")) headless = true;
        else if (a.rfind(L"--user-data-dir=", 0) == 0) dataDir = a.substr(16);
        else if (a == L"--help" || a == L"-h") {
            printf("anoa-engine — WebView2 browser with a Chrome DevTools Protocol endpoint\n\n"
                   "usage: anoa-engine [url] [--remote-debugging-port=9222] [--remote-allow-origins=<origin,...|*>] [--user-data-dir=<path>] [--headless]\n");
            return 0;
        } else if (a.rfind(L"-", 0) != 0) url = normalizeURL(a);
    }
    LocalFree(argv);
    if (dataDir.empty()) {
        wchar_t* local = nullptr;
        SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
        dataDir = std::wstring(local) + L"\\anoa-engine";
        CoTaskMemFree(local);
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"anoa-engine";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    gWnd = CreateWindowW(L"anoa-engine", L"anoa-engine", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 836 + kBar, nullptr, nullptr, inst, nullptr);
    gEdit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 0, 0, gWnd, nullptr, inst, nullptr);
    SendMessageW(gEdit, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    gEditProc = (WNDPROC)SetWindowLongPtrW(gEdit, GWLP_WNDPROC, (LONG_PTR)editProc);
    // Headless: the host window is never shown; WebView2 is told it is visible so it keeps rendering.
    if (!headless) ShowWindow(gWnd, show);
    layout();

    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (port >= 0) {
        std::wstring args = L"--remote-debugging-port=" + std::to_wstring(port) + extra;
        options->put_AdditionalBrowserArguments(args.c_str());
    }
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, dataDir.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([url, port, dataDir](HRESULT, ICoreWebView2Environment* env) -> HRESULT {
            if (!env) { MessageBoxW(gWnd, L"WebView2 Runtime is not available.", L"anoa-engine", MB_ICONERROR); return S_OK; }
            return env->CreateCoreWebView2Controller(gWnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [url, port, dataDir](HRESULT, ICoreWebView2Controller* c) -> HRESULT {
                    if (!c) return S_OK;
                    gController = c;
                    gController->put_IsVisible(TRUE);
                    gController->get_CoreWebView2(&gView);
                    layout();
                    EventRegistrationToken tok;
                    gView->add_SourceChanged(Callback<ICoreWebView2SourceChangedEventHandler>([](ICoreWebView2* v, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
                        LPWSTR src = nullptr;
                        v->get_Source(&src);
                        if (GetFocus() != gEdit) SetWindowTextW(gEdit, wcscmp(src, L"about:blank") ? src : L"");
                        CoTaskMemFree(src);
                        return S_OK;
                    }).Get(), &tok);
                    gView->add_DocumentTitleChanged(Callback<ICoreWebView2DocumentTitleChangedEventHandler>([](ICoreWebView2* v, IUnknown*) -> HRESULT {
                        LPWSTR t = nullptr;
                        v->get_DocumentTitle(&t);
                        SetWindowTextW(gWnd, t && *t ? t : L"anoa-engine");
                        CoTaskMemFree(t);
                        return S_OK;
                    }).Get(), &tok);
                    gView->Navigate(url.c_str());
                    // Announce only now: clients expect the page target to exist when they connect.
                    if (port >= 0) announceDevTools(dataDir);
                    return S_OK;
                }).Get());
        }).Get());
    if (FAILED(hr)) { MessageBoxW(gWnd, L"WebView2 Runtime is not installed.", L"anoa-engine", MB_ICONERROR); return 1; }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
