// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Linux backend: GTK3 window + WebKitGTK (webkit2gtk-4.1, WebKitGTK >= 2.40).

#include <gdk/gdk.h>
#include <gtk/gtk.h>
#include <libsoup/soup.h>
#include <webkit2/webkit2.h>

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include "../browser.hpp"
#include "../launch.hpp"

class GtkTab;

/// G_CALLBACK is a macro, which breaks on commas inside lambdas.
template <class F> static GCallback CB(F* f) { return (GCallback)f; }
static long gWindowSeq = 0;

static const char* worldArg(const std::string& name) { return name.empty() ? nullptr : name.c_str(); }

static std::string gerrorText(GError* e) {
    if (!e) return "net::ERR_FAILED";
    if (e->domain == WEBKIT_NETWORK_ERROR && e->code == WEBKIT_NETWORK_ERROR_CANCELLED) return "net::ERR_ABORTED";
    if (e->domain == WEBKIT_POLICY_ERROR) return "net::ERR_ABORTED";
    if (e->domain == G_RESOLVER_ERROR) return "net::ERR_NAME_NOT_RESOLVED";
    if (e->domain == G_TLS_ERROR) return "net::ERR_CERT_INVALID";
    if (e->domain == G_IO_ERROR) {
        switch (e->code) {
        case G_IO_ERROR_CONNECTION_REFUSED: return "net::ERR_CONNECTION_REFUSED";
        case G_IO_ERROR_TIMED_OUT: return "net::ERR_TIMED_OUT";
        case G_IO_ERROR_HOST_NOT_FOUND: return "net::ERR_NAME_NOT_RESOLVED";
        case G_IO_ERROR_CONNECTION_CLOSED: return "net::ERR_CONNECTION_RESET";
        case G_IO_ERROR_NETWORK_UNREACHABLE: case G_IO_ERROR_HOST_UNREACHABLE: return "net::ERR_INTERNET_DISCONNECTED";
        case G_IO_ERROR_CANCELLED: return "net::ERR_ABORTED";
        }
    }
    // Soup reports connection errors as plain messages in some versions.
    std::string m = e->message ? e->message : "";
    if (m.find("refused") != std::string::npos) return "net::ERR_CONNECTION_REFUSED";
    if (m.find("resolve") != std::string::npos) return "net::ERR_NAME_NOT_RESOLVED";
    return "net::ERR_FAILED";
}

class GtkTab : public Tab {
public:
    GtkWidget* window = nullptr;
    GtkWidget* toolbar = nullptr;
    GtkWidget* entry = nullptr;
    WebKitWebView* view = nullptr;
    WebKitUserContentManager* ucm = nullptr;
    long winId = ++gWindowSeq;
    bool ownsController;
    bool firstLoad = true, initialLoading = false, loadFailed = false, leftDown = false;
    bool announced = true;   // false until the initial about:blank has loaded (see createTab)
    std::set<std::string> registered;
    WebKitScriptDialog* pendingDialog = nullptr;

    GtkTab(BrowserContext* c, WebKitWebView* related) {
        ctx = c;
        ownsController = related == nullptr;
        if (related) {
            view = WEBKIT_WEB_VIEW(webkit_web_view_new_with_related_view(related));
            ucm = webkit_web_view_get_user_content_manager(view);
            firstLoad = false;
        } else {
            ucm = webkit_user_content_manager_new();
            view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "web-context", (WebKitWebContext*)c->store, "user-content-manager", ucm, nullptr));
        }
        WebKitSettings* s = webkit_web_view_get_settings(view);
        webkit_settings_set_enable_developer_extras(s, TRUE);
        webkit_settings_set_javascript_can_open_windows_automatically(s, TRUE);
        // No back-forward cache (Playwright turns Chromium's off too): a page restored from it skips its load, and a JS
        // call still waiting in the page it froze never answers, so a CDP call made across Back hung for good.
        webkit_settings_set_enable_page_cache(s, FALSE);

        if (gBrowser.headless) {
            // No GPU under Xvfb anyway; without accelerated compositing, CSS animations are painted, so
            // snapshots (and the screencast) see them instead of a frozen first frame.
            webkit_settings_set_hardware_acceleration_policy(s, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
            // Rendered into an off-screen buffer: nothing is mapped on the display.
            window = gtk_offscreen_window_new();
            gtk_widget_set_size_request(GTK_WIDGET(view), gLaunch.width, gLaunch.height);
            gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(view));
            connectSignals();
            return;
        }
        window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_default_size(GTK_WINDOW(window), gLaunch.width, gLaunch.height + 36);   // + the toolbar
        gtk_window_set_title(GTK_WINDOW(window), "New Tab");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(toolbar), 4);
        auto button = [&](const char* icon, GCallback cb) {
            GtkWidget* b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
            gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
            g_signal_connect_swapped(b, "clicked", cb, view);
            gtk_box_pack_start(GTK_BOX(toolbar), b, FALSE, FALSE, 0);
        };
        button("go-previous", G_CALLBACK(webkit_web_view_go_back));
        button("go-next", G_CALLBACK(webkit_web_view_go_forward));
        button("view-refresh", G_CALLBACK(webkit_web_view_reload));
        entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Search or enter address");
        gtk_box_pack_start(GTK_BOX(toolbar), entry, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(box), toolbar, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), GTK_WIDGET(view), TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(window), box);

        g_signal_connect(entry, "activate", CB(+[](GtkEntry* e, GtkTab* t) {
            auto u = normalizeURL(gtk_entry_get_text(e));
            if (!u.empty()) { t->load(u, ""); gtk_widget_grab_focus(GTK_WIDGET(t->view)); }
        }), this);
        connectSignals();
    }

    void connectSignals() {
        g_signal_connect(window, "destroy", CB(+[](GtkWidget*, GtkTab* t) { t->window = nullptr; t->onClosed(); }), this);
        g_signal_connect(view, "close", CB(+[](WebKitWebView*, GtkTab* t) { t->close(); }), this);
        g_signal_connect(view, "notify::title", CB(+[](GObject*, GParamSpec*, GtkTab* t) {
            const char* title = webkit_web_view_get_title(t->view);
            if (!gBrowser.headless) gtk_window_set_title(GTK_WINDOW(t->window), title && *title ? title : t->urlString().c_str());
            t->onTitle();
        }), this);
        g_signal_connect(view, "notify::uri", CB(+[](GObject*, GParamSpec*, GtkTab* t) {
            if (!t->entry || gtk_widget_has_focus(t->entry)) return;
            auto u = t->url();
            gtk_entry_set_text(GTK_ENTRY(t->entry), u == "about:blank" ? "" : u.c_str());
        }), this);
        g_signal_connect(view, "load-changed", CB(+[](WebKitWebView*, WebKitLoadEvent ev, GtkTab* t) { t->loadChanged(ev); }), this);
        g_signal_connect(view, "load-failed", CB(+[](WebKitWebView*, WebKitLoadEvent, char*, GError* e, GtkTab* t) -> gboolean {
            t->loadFailed = true;
            if (t->initialLoading) { t->initialLoading = false; t->announce(); return TRUE; }
            bool cancelled = e && ((e->domain == WEBKIT_NETWORK_ERROR && e->code == WEBKIT_NETWORK_ERROR_CANCELLED) ||
                                   (e->domain == G_IO_ERROR && e->code == G_IO_ERROR_CANCELLED));
            t->onFail(gerrorText(e), cancelled);
            return FALSE;
        }), this);
        g_signal_connect(view, "decide-policy", CB(+[](WebKitWebView*, WebKitPolicyDecision* d, WebKitPolicyDecisionType type, GtkTab*) -> gboolean {
            // Content the view cannot show is saved instead (download-started on the web context).
            if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE && !webkit_response_policy_decision_is_mime_type_supported(WEBKIT_RESPONSE_POLICY_DECISION(d))) {
                G_GNUC_BEGIN_IGNORE_DEPRECATIONS
                webkit_policy_decision_download(d);
                G_GNUC_END_IGNORE_DEPRECATIONS
                return TRUE;
            }
            return FALSE;
        }), this);
        g_signal_connect(view, "web-process-terminated", CB(+[](WebKitWebView*, WebKitWebProcessTerminationReason, GtkTab* t) { t->onCrash(); }), this);
        g_signal_connect(view, "create", CB(+[](WebKitWebView*, WebKitNavigationAction* a, GtkTab* t) -> GtkWidget* {
            WebKitURIRequest* req = webkit_navigation_action_get_request(a);
            t->onWindowOpen(req ? webkit_uri_request_get_uri(req) : "");
            auto* p = new GtkTab(t->ctx, t->view);
            p->openerId = t->id;
            g_signal_connect(p->view, "ready-to-show", CB(+[](WebKitWebView*, GtkTab* p) { gtk_widget_show_all(p->window); }), p);
            gBrowser.added(p, true);
            return GTK_WIDGET(p->view);
        }), this);
        g_signal_connect(view, "script-dialog", CB(+[](WebKitWebView*, WebKitScriptDialog* d, GtkTab* t) -> gboolean {
            const char* types[] = {"alert", "confirm", "prompt", "beforeunload"};
            auto type = webkit_script_dialog_get_dialog_type(d);
            if (!gBrowser.wantsDialogs(t)) {
                if (!gBrowser.headless && !gBrowser.isAttached(t)) return FALSE;   // default GTK dialog
                // Driven but nobody handles dialogs, or nobody can see one: answer so the page never blocks.
                if (type == WEBKIT_SCRIPT_DIALOG_CONFIRM || type == WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM) webkit_script_dialog_confirm_set_confirmed(d, TRUE);
                if (type == WEBKIT_SCRIPT_DIALOG_PROMPT) webkit_script_dialog_prompt_set_text(d, webkit_script_dialog_prompt_get_default_text(d));
                return TRUE;   // handled synchronously: close() is only for dialogs kept with ref()
            }
            std::string def = type == WEBKIT_SCRIPT_DIALOG_PROMPT ? webkit_script_dialog_prompt_get_default_text(d) : "";
            webkit_script_dialog_ref(d);
            t->onDialog(types[type], webkit_script_dialog_get_message(d), def, [d, type](bool ok, std::string text) {
                if (type == WEBKIT_SCRIPT_DIALOG_CONFIRM || type == WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM) webkit_script_dialog_confirm_set_confirmed(d, ok);
                if (type == WEBKIT_SCRIPT_DIALOG_PROMPT && ok) webkit_script_dialog_prompt_set_text(d, text.c_str());
                webkit_script_dialog_close(d);
                webkit_script_dialog_unref(d);
            });
            return TRUE;
        }), this);
        // ponytail: popups share the opener's content manager and WebKitGTK does not say which view sent a
        // message, so popup messages are attributed to the opener; per-view managers would fix it.
        if (ownsController) {
            g_signal_connect(ucm, "script-message-received::anoa", CB(+[](WebKitUserContentManager*, WebKitJavascriptResult* r, GtkTab* t) {
                JSCValue* v = webkit_javascript_result_get_js_value(r);
                if (t->initialLoading || !jsc_value_is_string(v)) return;
                char* s = jsc_value_to_string(v);
                t->onMessage("", s);
                g_free(s);
            }), this);
        }
        registerWorld("");
    }

    ~GtkTab() override {
        g_signal_handlers_disconnect_by_data(ucm, this);
    }

    /// WebKitGTK does not cancel the initial about:blank when another load is requested, so the tab is only
    /// handed to CDP clients once that load is done (Chrome's initial document is synchronous too).
    void announce() {
        if (announced) return;
        announced = true;
        gBrowser.added(this, false);
    }

    void show(bool background) {
        gtk_widget_show_all(window);
        if (!background && !gBrowser.headless) gtk_window_present(GTK_WINDOW(window));
        if (gBrowser.headless) activate();
    }
    /// An offscreen window never gets keyboard focus from anyone, and WebKit paints the text caret (and answers
    /// document.hasFocus()) only in a focused view. So the view is told it has focus, the way GTK tells a real one.
    /// (Told to the toplevel instead, the offscreen window draws an X BadWindow error and the process dies.)
    void activate() {
        if (!gBrowser.headless) return;
        if (!gtk_widget_has_focus(GTK_WIDGET(view))) gtk_widget_grab_focus(GTK_WIDGET(view));
        GdkWindow* gw = gtk_widget_get_window(GTK_WIDGET(view));
        if (!gw) return;
        GdkEvent* fe = gdk_event_new(GDK_FOCUS_CHANGE);
        fe->focus_change.window = GDK_WINDOW(g_object_ref(gw));
        fe->focus_change.send_event = TRUE;
        fe->focus_change.in = TRUE;
        gtk_widget_send_focus_change(GTK_WIDGET(view), fe);
        gdk_event_free(fe);
    }

    void loadChanged(WebKitLoadEvent ev) {
        if (initialLoading) {
            if (ev == WEBKIT_LOAD_FINISHED) { initialLoading = false; dclFired = true; announce(); }
            return;
        }
        switch (ev) {
        case WEBKIT_LOAD_STARTED:
            loadFailed = false;
            onProvisionalStart();
            break;
        case WEBKIT_LOAD_COMMITTED: {
            if (WebKitWebResource* res = webkit_web_view_get_main_resource(view)) {
                if (WebKitURIResponse* r = webkit_web_resource_get_response(res)) {
                    json headers = json::object();
                    if (SoupMessageHeaders* h = webkit_uri_response_get_http_headers(r)) {
                        soup_message_headers_foreach(h, +[](const char* k, const char* v, gpointer data) { (*(json*)data)[k] = v; }, &headers);
                    }
                    const char* mime = webkit_uri_response_get_mime_type(r);
                    int status = (int)webkit_uri_response_get_status_code(r);
                    onResponse(status ? status : 200, headers, mime ? mime : "", webkit_uri_response_get_uri(r));
                }
            }
            onCommit();
            break;
        }
        case WEBKIT_LOAD_FINISHED:
            if (!loadFailed) onFinish();   // load-failed is followed by LOAD_FINISHED
            break;
        default: break;
        }
    }

    // ---- Tab ops ----
    void load(const std::string& u, const std::string& referrer) override {
        if (firstLoad && u == "about:blank") initialLoading = true;   // silent, like Chrome's initial document
        firstLoad = false;
        WebKitURIRequest* req = webkit_uri_request_new(u.c_str());
        if (SoupMessageHeaders* h = webkit_uri_request_get_http_headers(req)) {
            if (!referrer.empty()) soup_message_headers_replace(h, "Referer", referrer.c_str());
            for (auto& [k, v] : extraHeaders.items()) if (v.is_string()) soup_message_headers_replace(h, k.c_str(), v.get<std::string>().c_str());
        }
        webkit_web_view_load_request(view, req);
        g_object_unref(req);
    }
    void reload(bool ignoreCache) override { ignoreCache ? webkit_web_view_reload_bypass_cache(view) : webkit_web_view_reload(view); }
    void stop() override { webkit_web_view_stop_loading(view); }
    std::vector<HistoryItem> history(int& current) override {
        WebKitBackForwardList* l = webkit_web_view_get_back_forward_list(view);
        GList* back = webkit_back_forward_list_get_back_list(l);
        GList* fwd = webkit_back_forward_list_get_forward_list(l);
        int nb = (int)g_list_length(back), nf = (int)g_list_length(fwd);
        g_list_free(back);
        g_list_free(fwd);
        std::vector<HistoryItem> v;
        for (int i = -nb; i <= nf; i++) {
            WebKitBackForwardListItem* it = webkit_back_forward_list_get_nth_item(l, i);
            if (!it) continue;
            const char* title = webkit_back_forward_list_item_get_title(it);
            v.push_back({webkit_back_forward_list_item_get_uri(it), title ? title : ""});
        }
        current = nb;
        return v;
    }
    void goToHistory(int index) override {
        WebKitBackForwardList* l = webkit_web_view_get_back_forward_list(view);
        GList* back = webkit_back_forward_list_get_back_list(l);
        int nb = (int)g_list_length(back);
        g_list_free(back);
        if (WebKitBackForwardListItem* it = webkit_back_forward_list_get_nth_item(l, index - nb)) webkit_web_view_go_to_back_forward_list_item(view, it);
    }

    struct JSCall { std::function<void(bool, std::string, bool)> cb; };
    void callJS(int w, const std::string& body, const std::string& arg, std::function<void(bool, std::string, bool)> cb) override {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&b, "{sv}", "__wkPj", g_variant_new_string(arg.c_str()));
        webkit_web_view_call_async_javascript_function(view, body.c_str(), -1, g_variant_builder_end(&b), worldArg(worldNames[w]), nullptr, nullptr,
            +[](GObject* src, GAsyncResult* res, gpointer data) {
                std::unique_ptr<JSCall> c((JSCall*)data);
                GError* err = nullptr;
                JSCValue* v = webkit_web_view_call_async_javascript_function_finish(WEBKIT_WEB_VIEW(src), res, &err);
                if (!v) {
                    bool jsExc = err && err->domain == WEBKIT_JAVASCRIPT_ERROR && err->code == WEBKIT_JAVASCRIPT_ERROR_SCRIPT_FAILED;
                    std::string msg = err ? err->message : "JavaScript error";
                    if (err) g_error_free(err);
                    return c->cb(false, msg, jsExc);
                }
                char* s = jsc_value_is_string(v) ? jsc_value_to_string(v) : g_strdup("");
                std::string out = s;
                g_free(s);
                g_object_unref(v);
                c->cb(true, out, false);
            }, new JSCall{std::move(cb)});
    }
    void evalJS(int w, const std::string& src) override {
        webkit_web_view_evaluate_javascript(view, src.c_str(), -1, worldArg(worldNames[w]), nullptr, nullptr, nullptr, nullptr);
    }
    void applyScripts() override {
        if (!ownsController) return;
        webkit_user_content_manager_remove_all_scripts(ucm);
        for (auto& [src, w] : allScripts()) {
            WebKitUserScript* s = w == 0
                ? webkit_user_script_new(src.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr)
                : webkit_user_script_new_for_world(src.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                                   worldNames[w].c_str(), nullptr, nullptr);
            webkit_user_content_manager_add_script(ucm, s);
            webkit_user_script_unref(s);
        }
    }
    void registerWorld(const std::string& name) override {
        if (!registered.insert(name).second) return;
        if (name.empty()) webkit_user_content_manager_register_script_message_handler(ucm, "anoa");
        else webkit_user_content_manager_register_script_message_handler_in_world(ucm, "anoa", name.c_str());
    }

    struct Shot { ViewRect r; double scale, dpr; std::string fmt; int quality; std::function<void(bool, std::string)> cb; int viewW; };
    void screenshot(ViewRect r, double scale, const std::string& fmt, int quality, std::function<void(bool, std::string)> cb) override {
        auto* s = new Shot{r, scale, this->scale(), fmt, quality, std::move(cb), gtk_widget_get_allocated_width(GTK_WIDGET(view))};
        if (s->r.w <= 0 || s->r.h <= 0) s->r = {0, 0, (double)gtk_widget_get_allocated_width(GTK_WIDGET(view)), (double)gtk_widget_get_allocated_height(GTK_WIDGET(view))};
        webkit_web_view_get_snapshot(view, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr,
            +[](GObject* src, GAsyncResult* res, gpointer data) {
                std::unique_ptr<Shot> s((Shot*)data);
                GError* err = nullptr;
                cairo_surface_t* surf = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(src), res, &err);
                if (!surf) { std::string m = err ? err->message : "Unable to capture screenshot"; if (err) g_error_free(err); return s->cb(false, m); }
                double srcScale = (double)cairo_image_surface_get_width(surf) / std::max(1, s->viewW);   // surface px per CSS px
                int pw = std::max(1, (int)llround(s->r.w * s->dpr * s->scale)), ph = std::max(1, (int)llround(s->r.h * s->dpr * s->scale));
                // JPEG has no alpha: an RGB24 surface gives an RGB pixbuf. gdk-pixbuf ≥ 2.44 saves through glycin,
                // whose JPEG encoder refuses RGBA outright (the frame came back empty on Ubuntu 26.04).
                cairo_surface_t* out = cairo_image_surface_create(s->fmt == "jpeg" ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32, pw, ph);
                cairo_t* cr = cairo_create(out);
                double k = pw / (s->r.w * srcScale);
                cairo_scale(cr, k, k);
                cairo_set_source_surface(cr, surf, -s->r.x * srcScale, -s->r.y * srcScale);
                cairo_paint(cr);
                cairo_destroy(cr);
                cairo_surface_destroy(surf);
                std::string bytes;
                if (s->fmt == "jpeg") {
                    GdkPixbuf* pb = gdk_pixbuf_get_from_surface(out, 0, 0, pw, ph);
                    gchar* buf = nullptr; gsize len = 0;
                    std::string q = std::to_string(s->quality);
                    gdk_pixbuf_save_to_buffer(pb, &buf, &len, "jpeg", nullptr, "quality", q.c_str(), nullptr);
                    bytes.assign(buf ? buf : "", len);
                    g_free(buf);
                    g_object_unref(pb);
                } else {
                    cairo_surface_write_to_png_stream(out, +[](void* c, const unsigned char* d, unsigned int n) -> cairo_status_t {
                        ((std::string*)c)->append((const char*)d, n);
                        return CAIRO_STATUS_SUCCESS;
                    }, &bytes);
                }
                cairo_surface_destroy(out);
                s->cb(true, base64(bytes));
            }, s);
    }

    struct Pdf { std::string path; std::function<void(bool, std::string)> cb; };
    void pdf(std::function<void(bool, std::string)> cb) override {
        char tmpl[] = "/tmp/anoa-XXXXXX.pdf";
        int fd = mkstemps(tmpl, 4);
        if (fd < 0) return cb(false, "Unable to create PDF");
        ::close(fd);
        auto* p = new Pdf{tmpl, std::move(cb)};
        WebKitPrintOperation* op = webkit_print_operation_new(view);
        GtkPrintSettings* ps = gtk_print_settings_new();
        std::string uri = "file://" + p->path;
        gtk_print_settings_set_printer(ps, "Print to File");
        gtk_print_settings_set(ps, GTK_PRINT_SETTINGS_OUTPUT_FILE_FORMAT, "pdf");
        gtk_print_settings_set(ps, GTK_PRINT_SETTINGS_OUTPUT_URI, uri.c_str());
        webkit_print_operation_set_print_settings(op, ps);
        g_signal_connect(op, "finished", CB(+[](WebKitPrintOperation* op, Pdf* p) {
            std::ifstream in(p->path, std::ios::binary);
            std::stringstream ss;
            ss << in.rdbuf();
            unlink(p->path.c_str());
            auto bytes = ss.str();
            bytes.empty() ? p->cb(false, "Printing failed") : p->cb(true, bytes);
            delete p;
            g_object_unref(op);
        }), p);
        webkit_print_operation_print(op);
        g_object_unref(ps);
    }

    void focus() override {
        if (!gBrowser.headless) gtk_window_present(GTK_WINDOW(window));
        gtk_widget_grab_focus(GTK_WIDGET(view));
        activate();
    }
    static guint state(int m) {
        guint s = 0;
        if (m & 1) s |= GDK_MOD1_MASK;
        if (m & 2) s |= GDK_CONTROL_MASK;
        if (m & 4) s |= GDK_META_MASK | GDK_SUPER_MASK;
        if (m & 8) s |= GDK_SHIFT_MASK;
        return s;
    }
    void mouse(const std::string& type, double x, double y, const std::string& button, int buttons, int clicks, int mods) override {
        GdkWindow* gw = gtk_widget_get_window(GTK_WIDGET(view));
        if (!gw) return;
        GdkSeat* seat = gdk_display_get_default_seat(gdk_window_get_display(gw));
        int btn = button == "right" ? 3 : button == "middle" ? 2 : 1;
        GdkEvent* ev;
        if (type == "mousePressed" || type == "mouseReleased") {
            bool press = type == "mousePressed";
            if (press) activate();
            if (btn == 1) leftDown = press;
            ev = gdk_event_new(press ? (clicks == 2 ? GDK_2BUTTON_PRESS : clicks == 3 ? GDK_3BUTTON_PRESS : GDK_BUTTON_PRESS) : GDK_BUTTON_RELEASE);
            ev->button.window = GDK_WINDOW(g_object_ref(gw));
            ev->button.x = x; ev->button.y = y;
            ev->button.button = btn;
            ev->button.state = state(mods) | (press ? 0 : GDK_BUTTON1_MASK);
            ev->button.time = GDK_CURRENT_TIME;
            gdk_event_set_device(ev, gdk_seat_get_pointer(seat));
            if (press && clicks > 1) {
                // GTK expects the plain press before a double/triple press.
                GdkEvent* plain = gdk_event_copy(ev);
                plain->type = GDK_BUTTON_PRESS;
                gtk_main_do_event(plain);
                gdk_event_free(plain);
            }
        } else {
            ev = gdk_event_new(GDK_MOTION_NOTIFY);
            ev->motion.window = GDK_WINDOW(g_object_ref(gw));
            ev->motion.x = x; ev->motion.y = y;
            ev->motion.state = state(mods) | ((leftDown || (buttons & 1)) ? GDK_BUTTON1_MASK : 0);
            ev->motion.time = GDK_CURRENT_TIME;
            gdk_event_set_device(ev, gdk_seat_get_pointer(seat));
        }
        gtk_main_do_event(ev);
        gdk_event_free(ev);
    }
    bool wheel(double x, double y, double dx, double dy) override {
        GdkWindow* gw = gtk_widget_get_window(GTK_WIDGET(view));
        if (!gw) return false;
        GdkEvent* ev = gdk_event_new(GDK_SCROLL);
        ev->scroll.window = GDK_WINDOW(g_object_ref(gw));
        ev->scroll.x = x; ev->scroll.y = y;
        ev->scroll.direction = GDK_SCROLL_SMOOTH;
        // WebKitGTK turns a smooth step into 40px (Scrollbar::pixelsPerLineStep) times its GTK multiplier of 2.15,
        // so dividing by 86 lands as dx/dy CSS px, as Chrome's mouseWheel does.
        ev->scroll.delta_x = dx / 86.0; ev->scroll.delta_y = dy / 86.0;
        ev->scroll.time = GDK_CURRENT_TIME;
        gdk_event_set_device(ev, gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_window_get_display(gw))));
        gtk_main_do_event(ev);
        gdk_event_free(ev);
        return true;
    }
    void key(const std::string& type, const std::string& key, const std::string& code, const std::string& text,
             const std::string& unmodified, int mods, bool repeat) override {
        static const std::map<std::string, guint> special = {
            {"Enter", GDK_KEY_Return}, {"Tab", GDK_KEY_Tab}, {"Backspace", GDK_KEY_BackSpace}, {"Escape", GDK_KEY_Escape},
            {"ArrowUp", GDK_KEY_Up}, {"ArrowDown", GDK_KEY_Down}, {"ArrowLeft", GDK_KEY_Left}, {"ArrowRight", GDK_KEY_Right},
            {"Delete", GDK_KEY_Delete}, {"Home", GDK_KEY_Home}, {"End", GDK_KEY_End}, {"PageUp", GDK_KEY_Page_Up}, {"PageDown", GDK_KEY_Page_Down},
            {"Shift", GDK_KEY_Shift_L}, {"Control", GDK_KEY_Control_L}, {"Alt", GDK_KEY_Alt_L}, {"Meta", GDK_KEY_Meta_L}};
        GdkWindow* gw = gtk_widget_get_window(GTK_WIDGET(view));
        if (!gw) return;
        if (!gtk_widget_has_focus(GTK_WIDGET(view))) gtk_widget_grab_focus(GTK_WIDGET(view));
        activate();
        guint keyval = 0;
        if (auto s = special.find(key); s != special.end()) keyval = s->second;
        else {
            std::string ch = !text.empty() ? text : key;
            if (!ch.empty()) keyval = gdk_unicode_to_keyval(g_utf8_get_char(ch.c_str()));
        }
        if (!keyval) return;
        GdkEvent* ev = gdk_event_new(type == "keyUp" ? GDK_KEY_RELEASE : GDK_KEY_PRESS);
        ev->key.window = GDK_WINDOW(g_object_ref(gw));
        ev->key.keyval = keyval;
        ev->key.state = state(mods);
        ev->key.time = GDK_CURRENT_TIME;
        GdkKeymapKey* keys = nullptr;
        gint n = 0;
        if (gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(gdk_window_get_display(gw)), keyval, &keys, &n) && n > 0)
            ev->key.hardware_keycode = (guint16)keys[0].keycode;
        g_free(keys);
        gdk_event_set_device(ev, gdk_seat_get_keyboard(gdk_display_get_default_seat(gdk_window_get_display(gw))));
        gtk_main_do_event(ev);
        gdk_event_free(ev);
    }
    void flushInput(std::function<void()> cb) override {
        // A JS round-trip queues behind the event IPC, so the page has handled the input when it returns.
        auto* c = new std::function<void()>(std::move(cb));
        webkit_web_view_evaluate_javascript(view, "0", -1, "__anoa_flush", nullptr, nullptr,
            +[](GObject* src, GAsyncResult* res, gpointer data) {
                std::unique_ptr<std::function<void()>> c((std::function<void()>*)data);
                if (JSCValue* v = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(src), res, nullptr)) g_object_unref(v);
                (*c)();
            }, c);
    }
    void setViewport(double w, double h) override {
        if (w <= 0 || h <= 0) return;
        if (gBrowser.headless) gtk_widget_set_size_request(GTK_WIDGET(view), (int)w, (int)h);
        else {
            // Whatever surrounds the view (toolbar, borders, box spacing) is the window size minus the view's.
            int ww, wh;
            gtk_window_get_size(GTK_WINDOW(window), &ww, &wh);
            int extraW = std::max(0, ww - gtk_widget_get_allocated_width(GTK_WIDGET(view)));
            int extraH = std::max(0, wh - gtk_widget_get_allocated_height(GTK_WIDGET(view)));
            gtk_window_resize(GTK_WINDOW(window), (int)w + extraW, (int)h + extraH);
        }
    }
    double backingScale() override { return gtk_widget_get_scale_factor(GTK_WIDGET(view)); }
    bool loading() override { return webkit_web_view_is_loading(view); }
    void setUserAgent(const std::string& ua) override { webkit_settings_set_user_agent(webkit_web_view_get_settings(view), ua.empty() ? nullptr : ua.c_str()); }
    void setMedia(const std::string&) override {}        // ponytail: WebKitGTK has no media-type emulation API
    void setColorScheme(const std::string&) override {}  // ponytail: no per-view color-scheme API in WebKitGTK 4.1
    void setJSEnabled(bool on) override { g_object_set(webkit_web_view_get_settings(view), "enable-javascript", on, nullptr); }
    void close() override { if (window) gtk_widget_destroy(window); }
    json bounds() override {
        int x, y, w, h;
        gtk_window_get_position(GTK_WINDOW(window), &x, &y);
        gtk_window_get_size(GTK_WINDOW(window), &w, &h);
        bool min = gdk_window_get_state(gtk_widget_get_window(window)) & GDK_WINDOW_STATE_ICONIFIED;
        return {{"left", x}, {"top", y}, {"width", w}, {"height", h}, {"windowState", min ? "minimized" : "normal"}};
    }
    void setBounds(const json& b) override {
        if (b.value("windowState", "") == "minimized") return gtk_window_iconify(GTK_WINDOW(window));
        gtk_window_deiconify(GTK_WINDOW(window));
        int x, y, w, h;
        gtk_window_get_position(GTK_WINDOW(window), &x, &y);
        gtk_window_get_size(GTK_WINDOW(window), &w, &h);
        gtk_window_move(GTK_WINDOW(window), b.value("left", x), b.value("top", y));
        gtk_window_resize(GTK_WINDOW(window), b.value("width", w), b.value("height", h));
    }
    long windowId() override { return winId; }
    std::string url() override { const char* u = webkit_web_view_get_uri(view); return u ? u : ""; }
    std::string title() override { const char* t = webkit_web_view_get_title(view); return t ? t : ""; }
};

// ---- downloads ----

static GtkTab* tabForView(WebKitWebView* v) {
    for (auto& t : gBrowser.tabs) if (static_cast<GtkTab*>(t.get())->view == v) return static_cast<GtkTab*>(t.get());
    return nullptr;
}

static void downloadStarted(WebKitWebContext*, WebKitDownload* dl, gpointer) {
    g_object_ref(dl);   // released when it finishes or fails
    WebKitURIRequest* req = webkit_download_get_request(dl);
    gBrowser.downloadBegan(tabForView(webkit_download_get_web_view(dl)), req ? webkit_uri_request_get_uri(req) : "", "", dl);
    g_signal_connect(dl, "decide-destination", CB(+[](WebKitDownload* dl, char* suggested, gpointer) -> gboolean {
        Download* d = gBrowser.downloadFor(dl);
        std::string path = gBrowser.downloadPath(suggested ? suggested : "");
        g_mkdir_with_parents(path.substr(0, path.rfind('/')).c_str(), 0755);
        if (d) { d->suggested = suggested ? suggested : ""; d->path = path; gBrowser.downloadUpdated(*d); }
        char* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
        webkit_download_set_destination(dl, uri);
        g_free(uri);
        return TRUE;
    }), nullptr);
    g_signal_connect(dl, "received-data", CB(+[](WebKitDownload* dl, guint64, gpointer) {
        if (Download* d = gBrowser.downloadFor(dl)) {
            d->received = (double)webkit_download_get_received_data_length(dl);
            if (WebKitURIResponse* r = webkit_download_get_response(dl)) d->total = (double)webkit_uri_response_get_content_length(r);
        }
    }), nullptr);
    g_signal_connect(dl, "failed", CB(+[](WebKitDownload* dl, GError* e, gpointer) {
        if (Download* d = gBrowser.downloadFor(dl)) {
            d->state = e && e->domain == WEBKIT_DOWNLOAD_ERROR && e->code == WEBKIT_DOWNLOAD_ERROR_CANCELLED_BY_USER ? "cancelled" : "interrupted";
            gBrowser.downloadUpdated(*d);
        }
    }), nullptr);
    g_signal_connect(dl, "finished", CB(+[](WebKitDownload* dl, gpointer) {
        if (Download* d = gBrowser.downloadFor(dl)) {   // still tracked: it did not fail
            d->received = (double)webkit_download_get_received_data_length(dl);
            if (d->total <= 0) d->total = d->received;
            d->state = "completed";
            gBrowser.downloadUpdated(*d);
        }
        g_object_unref(dl);
    }), nullptr);
}

// ---- headless without a display ----
//
// GTK needs a display connection even for an off-screen window. With --headless and no DISPLAY/WAYLAND_DISPLAY,
// start a private Xvfb that lives exactly as long as this process. (WPE WebKit would need no display at all,
// but Ubuntu does not package it; Xvfb is everywhere.)
static pid_t gXvfb = 0;

static std::string findInPath(const char* name) {
    const char* path = getenv("PATH");
    std::string p = path ? path : "/usr/bin:/bin";
    for (size_t i = 0; i <= p.size();) {
        size_t j = p.find(':', i);
        std::string cand = p.substr(i, j == std::string::npos ? std::string::npos : j - i) + "/" + name;
        if (access(cand.c_str(), X_OK) == 0) return cand;
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return "";
}

static void startPrivateXvfb() {
    std::string xvfb = findInPath("Xvfb");
    if (xvfb.empty()) {
        fprintf(stderr, "anoa: --headless on Linux needs a display or Xvfb (sudo apt install xvfb)\n");
        exit(1);
    }
    int n = 99;
    struct stat st;
    while (n < 400 && (stat(("/tmp/.X11-unix/X" + std::to_string(n)).c_str(), &st) == 0 || stat(("/tmp/.X" + std::to_string(n) + "-lock").c_str(), &st) == 0)) n++;
    std::string display = ":" + std::to_string(n);
    gXvfb = fork();
    if (gXvfb == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);   // dies with us, even on SIGKILL
        int devnull = open("/dev/null", O_RDWR);
        dup2(devnull, 0); dup2(devnull, 1); dup2(devnull, 2);
        execl(xvfb.c_str(), "Xvfb", display.c_str(), "-screen", "0", "1920x1080x24", "-nolisten", "tcp", "-noreset", (char*)nullptr);
        _exit(127);
    }
    std::string sock = "/tmp/.X11-unix/X" + std::to_string(n);
    for (int i = 0; i < 100 && stat(sock.c_str(), &st) != 0; i++) {
        if (waitpid(gXvfb, nullptr, WNOHANG) == gXvfb) { fprintf(stderr, "anoa: Xvfb exited\n"); exit(1); }
        usleep(50000);
    }
    setenv("DISPLAY", display.c_str(), 1);
    unsetenv("WAYLAND_DISPLAY");
    atexit([] { if (gXvfb > 0) kill(gXvfb, SIGTERM); });
}

namespace platform {

void init() {
    if (gBrowser.headless && !getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) startPrivateXvfb();
    if (!gtk_init_check(nullptr, nullptr)) {
        fprintf(stderr, "anoa: cannot open a display — set DISPLAY, or start with --headless\n");
        exit(1);
    }
}
void run() { gtk_main(); }
void quit() {
    if (gXvfb > 0) kill(gXvfb, SIGTERM);
    gtk_main_quit();
}

void busy(bool) {}

void later(int ms, std::function<void()> fn) {
    g_timeout_add_full(G_PRIORITY_DEFAULT, (guint)std::max(0, ms), +[](gpointer d) -> gboolean {
        std::unique_ptr<std::function<void()>> f((std::function<void()>*)d);
        (*f)();
        return G_SOURCE_REMOVE;
    }, new std::function<void()>(std::move(fn)), nullptr);
}

void post(std::function<void()> fn) {
    g_idle_add_full(G_PRIORITY_DEFAULT, +[](gpointer d) -> gboolean {
        std::unique_ptr<std::function<void()>> f((std::function<void()>*)d);
        (*f)();
        return G_SOURCE_REMOVE;
    }, new std::function<void()>(std::move(fn)), nullptr);
}

Tab* createTab(BrowserContext* ctx, const std::string& url, bool background) {
    auto* t = new GtkTab(ctx, nullptr);
    if (url != "about:blank") t->startURL = url;
    t->background = background;
    t->show(background);
    t->announced = false;
    t->load("about:blank", "");
    return t;
}

void* createStore(bool persistent, const std::string& profile) {
    WebKitWebsiteDataManager* mgr;
    if (!persistent) mgr = webkit_website_data_manager_new_ephemeral();
    else {
        // --user-data-dir / --profile-dir keeps the cache inside it; the default follows XDG. Named profiles nest in either.
        const std::string& d = gLaunch.dataDir;
        std::string dir = d.empty() ? std::string(g_get_user_data_dir()) + "/anoa/v2" : d;
        std::string cache = d.empty() ? std::string(g_get_user_cache_dir()) + "/anoa/v2" : d + "/cache";
        if (startsWith(profile, "profile:")) {
            dir += "/profiles/" + profile.substr(8);
            cache += "/profiles/" + profile.substr(8);
        }
        mgr = webkit_website_data_manager_new("base-data-directory", dir.c_str(), "base-cache-directory", cache.c_str(), nullptr);
        // Without this WebKitGTK keeps cookies in memory only, and a persistent profile forgets every login.
        g_mkdir_with_parents(dir.c_str(), 0700);
        webkit_cookie_manager_set_persistent_storage(webkit_website_data_manager_get_cookie_manager(mgr), (dir + "/cookies.sqlite").c_str(),
                                                     WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    }
    if (!gLaunch.proxy.empty()) {
        auto hosts = proxyBypassHosts();
        std::vector<const char*> ignore;
        for (auto& h : hosts) ignore.push_back(h.c_str());
        ignore.push_back(nullptr);
        WebKitNetworkProxySettings* ps = webkit_network_proxy_settings_new(gLaunch.proxy.c_str(), ignore.data());
        webkit_website_data_manager_set_network_proxy_settings(mgr, WEBKIT_NETWORK_PROXY_MODE_CUSTOM, ps);
        webkit_network_proxy_settings_free(ps);
    }
    WebKitWebContext* c = webkit_web_context_new_with_website_data_manager(mgr);
    g_object_unref(mgr);
    g_signal_connect(c, "download-started", G_CALLBACK(downloadStarted), nullptr);
    return c;
}

void destroyStore(void* store) { if (store) g_object_unref(store); }

void cancelDownload(void* handle) { webkit_download_cancel(WEBKIT_DOWNLOAD(handle)); }

static WebKitCookieManager* jar(BrowserContext* ctx) {
    return webkit_website_data_manager_get_cookie_manager(webkit_web_context_get_website_data_manager((WebKitWebContext*)ctx->store));
}

static Cookie fromSoup(SoupCookie* c) {
    Cookie k;
    k.name = soup_cookie_get_name(c);
    k.value = soup_cookie_get_value(c);
    k.domain = soup_cookie_get_domain(c);
    k.path = soup_cookie_get_path(c);
    if (GDateTime* e = soup_cookie_get_expires(c)) k.expires = (double)g_date_time_to_unix(e);
    k.httpOnly = soup_cookie_get_http_only(c);
    k.secure = soup_cookie_get_secure(c);
    switch (soup_cookie_get_same_site_policy(c)) {
    case SOUP_SAME_SITE_POLICY_STRICT: k.sameSite = "Strict"; break;
    case SOUP_SAME_SITE_POLICY_LAX: k.sameSite = "Lax"; break;
    default: break;
    }
    return k;
}

struct CookieList { std::function<void(std::vector<Cookie>)> cb; };

void getCookies(BrowserContext* ctx, std::function<void(std::vector<Cookie>)> cb) {
    webkit_cookie_manager_get_all_cookies(jar(ctx), nullptr, +[](GObject* src, GAsyncResult* res, gpointer data) {
        std::unique_ptr<CookieList> c((CookieList*)data);
        GList* list = webkit_cookie_manager_get_all_cookies_finish(WEBKIT_COOKIE_MANAGER(src), res, nullptr);
        std::vector<Cookie> v;
        for (GList* l = list; l; l = l->next) v.push_back(fromSoup((SoupCookie*)l->data));
        g_list_free_full(list, (GDestroyNotify)soup_cookie_free);
        c->cb(v);
    }, new CookieList{std::move(cb)});
}

struct Pending { int left; std::function<void()> cb; };
static void pendingDone(GObject*, GAsyncResult*, gpointer data) {
    auto* p = (Pending*)data;
    if (--p->left == 0) { p->cb(); delete p; }
}

static SoupCookie* toSoup(const Cookie& c) {
    SoupCookie* k = soup_cookie_new(c.name.c_str(), c.value.c_str(), c.domain.c_str(), c.path.empty() ? "/" : c.path.c_str(), -1);
    if (c.expires > 0) { GDateTime* d = g_date_time_new_from_unix_utc((gint64)c.expires); soup_cookie_set_expires(k, d); g_date_time_unref(d); }
    soup_cookie_set_http_only(k, c.httpOnly);
    soup_cookie_set_secure(k, c.secure);
    if (c.sameSite == "Strict") soup_cookie_set_same_site_policy(k, SOUP_SAME_SITE_POLICY_STRICT);
    else if (c.sameSite == "Lax") soup_cookie_set_same_site_policy(k, SOUP_SAME_SITE_POLICY_LAX);
    return k;
}

void setCookies(BrowserContext* ctx, const std::vector<Cookie>& list, std::function<void()> cb) {
    if (list.empty()) return cb();
    auto* p = new Pending{(int)list.size(), std::move(cb)};
    for (auto& c : list) {
        SoupCookie* k = toSoup(c);
        webkit_cookie_manager_add_cookie(jar(ctx), k, nullptr, pendingDone, p);
        soup_cookie_free(k);
    }
}

void deleteCookies(BrowserContext* ctx, const std::vector<Cookie>& list, std::function<void()> cb) {
    if (list.empty()) return cb();
    auto* p = new Pending{(int)list.size(), std::move(cb)};
    for (auto& c : list) {
        SoupCookie* k = toSoup(c);
        webkit_cookie_manager_delete_cookie(jar(ctx), k, nullptr, pendingDone, p);
        soup_cookie_free(k);
    }
}

}  // namespace platform
