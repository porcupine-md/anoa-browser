// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Minimal HTTP + WebSocket server for the DevTools endpoint (POSIX sockets, macOS/Linux).
// Bound to 127.0.0.1 with the same Host/Origin checks Chrome does. Socket I/O runs on worker
// threads; all browser state is touched on the UI thread via platform::post.

#include <cerrno>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>

#include "browser.hpp"
#include "view_html.hpp"
#include "ws.hpp"

std::string mcpHttp(const std::string& body, int* status);

namespace {

struct Client {
    int fd;
    std::mutex wmu;
    std::atomic<bool> closed{false};
    std::atomic<int> connId{0};

    bool writeAll(const std::string& d) {
        std::lock_guard<std::mutex> lk(wmu);
        size_t off = 0;
        while (off < d.size()) {
            ssize_t n = ::send(fd, d.data() + off, d.size() - off, 0);
            if (n <= 0) return false;
            off += n;
        }
        return true;
    }
    void sendFrame(uint8_t op, const std::string& payload) {
        if (!closed) writeAll(ws::frame(op, payload, false));
    }
    void close() {
        if (closed.exchange(true)) return;
        ::shutdown(fd, SHUT_RDWR);
    }
};

void respond(Client& c, int code, const std::string& body, const std::string& type = "application/json; charset=UTF-8", const std::string& extra = "") {
    const char* reason = code == 200 ? "OK" : code == 202 ? "Accepted" : code == 302 ? "Found" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized"
                       : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : code == 410 ? "Gone" : "Internal Server Error";
    c.writeAll("HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\nContent-Type: " + type + "\r\nContent-Length: " +
               std::to_string(body.size()) + "\r\n" + extra + "Connection: close\r\n\r\n" + body);
    c.close();
}

bool isLocalHost(std::string host) {
    if (startsWith(host, "[")) host = host.substr(1, host.find(']') - 1);
    else if (auto i = host.rfind(':'); i != std::string::npos) host = host.substr(0, i);
    if (host == "localhost") return true;
    in_addr a4; in6_addr a6;
    return inet_pton(AF_INET, host.c_str(), &a4) == 1 || inet_pton(AF_INET6, host.c_str(), &a6) == 1;
}

/// /json/* endpoints (runs on the UI thread).
void http(std::shared_ptr<Client> c, const std::string& path, const std::string& query, const std::string& host) {
    if (path == "/json/version" || path == "/json/version/")
        return respond(*c, 200, json{{"Browser", std::string(kProduct) + "/" + kAppVersion}, {"Protocol-Version", "1.3"},
                                     {"User-Agent", "Mozilla/5.0 AppleWebKit/605.1.15 (KHTML, like Gecko)"}, {"V8-Version", ""},
                                     {"WebKit-Version", ""}, {"webSocketDebuggerUrl", "ws://" + host + "/devtools/browser/" + gBrowser.id},
#ifdef __APPLE__
                                     {"anoaPlatform", "macos"}
#else
                                     {"anoaPlatform", "linux"}
#endif
                                    }.dump());
    if (path == "/json" || path == "/json/" || path == "/json/list" || path == "/json/list/") {
        json a = json::array();
        for (auto& t : gBrowser.tabs) a.push_back(t->listJSON(host));
        return respond(*c, 200, a.dump());
    }
    if (path == "/json/new") {
        std::string u;
        for (size_t i = 0; i < query.size(); i++) {
            if (query[i] == '%' && i + 2 < query.size()) { u += (char)std::stoi(query.substr(i + 1, 2), nullptr, 16); i += 2; }
            else u += query[i];
        }
        auto t = gBrowser.newTab(u.empty() ? "about:blank" : normalizeURL(u));
        return respond(*c, 200, t->listJSON(host).dump());
    }
    if (startsWith(path, "/json/activate/")) {
        if (auto t = gBrowser.tab(path.substr(15))) { t->focus(); return respond(*c, 200, "Target activated", "text/plain"); }
    }
    if (startsWith(path, "/json/close/")) {
        if (auto t = gBrowser.tab(path.substr(12))) { t->close(); return respond(*c, 200, "Target is closing", "text/plain"); }
    }
    respond(*c, 404, "Not found", "text/plain");
}

void serve(int fd) {
    auto c = std::make_shared<Client>();
    c->fd = fd;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    std::string buf;
    char tmp[65536];
    auto readMore = [&]() -> bool {
        ssize_t n;
        do n = ::recv(fd, tmp, sizeof tmp, 0); while (n < 0 && errno == EINTR);   // a signal is not the client leaving
        if (n <= 0) return false;
        buf.append(tmp, n);
        return true;
    };

    // ---- HTTP request head ----
    size_t end;
    while ((end = buf.find("\r\n\r\n")) == std::string::npos) {
        if (buf.size() > 65536 || !readMore()) { ::close(fd); return; }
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

    // DNS-rebinding guard, same rule as Chrome.
    if (!isLocalHost(host) && gBrowser.authToken.empty()) { respond(*c, 500, "Host header is specified and is not an IP address or localhost.", "text/plain"); ::close(fd); return; }

    // /setup: how to connect, for someone holding only the address. Public, and carries no secret.
    if (path == "/setup") {
        respond(*c, 200, "<!doctype html><meta charset=utf-8><title>anoa</title><style>body{font:15px/1.5 system-ui;max-width:42em;margin:2em auto;padding:0 1em}code,pre{background:#f3f3f3;border-radius:4px;padding:.1em .3em}</style>"
                         "<h1>anoa</h1><p>A browser driven over the Chrome DevTools Protocol, a CLI and MCP.</p>"
                         "<h2>CLI</h2><pre>anoa open example.com --host " + host + " --token &lt;token&gt;\nanoa snapshot -i\nanoa click @e2</pre>"
                         "<h2>MCP</h2><p>POST JSON-RPC to <code>/mcp</code> on this address (Streamable HTTP), or run <code>anoa mcp</code> for stdio.</p>"
                         "<h2>CDP</h2><p><code>/json/version</code> lists the WebSocket endpoint for Puppeteer, Playwright and other clients.</p>"
                         "<p>When the browser was started with <code>--auth-token</code>, send <code>Authorization: Bearer &lt;token&gt;</code> or <code>?token=</code>; the token is in the browser's log.</p>",
                "text/html; charset=utf-8");
        ::close(fd);
        return;
    }

    {
        int code;
        std::string body, extra;
        if (v1Render(path, query, code, body, extra)) { respond(*c, code, body, "text/plain; charset=utf-8", extra); ::close(fd); return; }
    }

    // --auth-token: "Authorization: Bearer <token>", "?token=<token>" or the viewer's cookie, on every request.
    if (!gBrowser.authToken.empty()) {
        if (requestToken(h, query) != gBrowser.authToken) {
            if (path == "/mcp") respond(*c, 401, R"({"jsonrpc":"2.0","id":null,"error":{"code":-32001,"message":"unauthorized: send the --auth-token as a Bearer token"}})");
            else if (path == "/view" || path == "/view/") respond(*c, 401, kViewTokenHtml, "text/html; charset=utf-8");
            else respond(*c, 401, "Unauthorized", "text/plain");
            ::close(fd);
            return;
        }
    }

    // The viewer: a page that is a CDP client of this server (src/view_html.hpp).
    if (path == "/view" || path == "/view/") {
        respond(*c, 200, viewHtml(), "text/html; charset=utf-8", gBrowser.authToken.empty() ? "" : tokenCookieHeader());
        ::close(fd);
        return;
    }

    // MCP over Streamable HTTP: one JSON-RPC message per POST, answered with JSON (no SSE).
    if (path == "/mcp") {
        if (line0.compare(0, 5, "POST ") != 0) { respond(*c, 405, "POST a JSON-RPC message", "text/plain"); ::close(fd); return; }
        // A web page must not drive the browser: only trusted origins (or none, as from a CLI) get through.
        if (!originAllowed(h, host)) {
            respond(*c, 403, json{{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32001}, {"message", "origin not allowed: " + h["origin"]}}}}.dump());
            ::close(fd);
            return;
        }
        size_t len = h.count("content-length") ? strtoul(h["content-length"].c_str(), nullptr, 10) : 0;
        if (len > (64u << 20)) { respond(*c, 400, "too large", "text/plain"); ::close(fd); return; }
        while (buf.size() < len) if (!readMore()) { ::close(fd); return; }
        int status = 200;
        std::string reply = mcpHttp(buf.substr(0, len), &status);
        respond(*c, status, reply);
        ::close(fd);
        if (gBrowser.closeAfterReply) platform::post([] { platform::quit(); });
        return;
    }

    std::string upgrade = h["upgrade"];
    for (auto& ch : upgrade) ch = (char)tolower(ch);
    if (upgrade != "websocket") {
        platform::post([c, path, query, host] { http(c, path, query, host); });
        // The UI thread answers and shuts the socket down; wait for that before closing the fd.
        for (ssize_t n; (n = ::recv(fd, tmp, sizeof tmp, 0)) > 0 || (n < 0 && errno == EINTR);) {}
        ::close(fd);
        return;
    }
    if (!originAllowed(h, host)) {
        auto o = h["origin"];
        respond(*c, 403, "Rejected an incoming WebSocket connection from the " + o + " origin. Use the command line flag --remote-allow-origins=" + o +
                         " to allow connections from this origin or --remote-allow-origins=* to allow all origins.", "text/plain");
        ::close(fd);
        return;
    }
    std::string pageTab;
    if (startsWith(path, "/devtools/page/")) pageTab = path.substr(15);
    else if (!startsWith(path, "/devtools/browser")) { respond(*c, 404, "Not found", "text/plain"); ::close(fd); return; }

    std::string accept = ws::acceptKey(h["sec-websocket-key"]);
    c->writeAll("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n");
    platform::post([c, pageTab] {
        if (!pageTab.empty() && !gBrowser.tab(pageTab)) return c->close();
        auto conn = gBrowser.addConn([c](const std::string& s) { DLOG("<- %.400s\n", s.c_str()); c->sendFrame(0x1, s); }, [c] { c->close(); }, pageTab);
        c->connId = conn->id;
    });

    // ---- WebSocket frames ----
    std::string frag;
    while (!c->closed) {
        ws::parse(buf, frag, [&](int op, std::string payload) {
            if (op == 1) {
                DLOG("-> %.400s\n", payload.c_str());
                platform::post([c, text = std::move(payload)] {
                    auto it = gBrowser.conns.find(c->connId);
                    if (it != gBrowser.conns.end()) it->second->handle(text);
                });
            } else if (op == 8) c->close();
            else if (op == 9) c->sendFrame(0xA, payload);
        });
        if (c->closed || !readMore()) break;
    }
    c->close();
    platform::post([c] { gBrowser.connClosed(c->connId); });
    ::close(fd);
}

}  // namespace

/// Starts listening on 127.0.0.1:port (0 = any free port). Returns the bound port or -1.
int startServer(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    // ponytail: IPv4 only (--bind 0.0.0.0 / an interface address); add IPv6 when someone needs it.
    if (inet_pton(AF_INET, gBrowser.bindAddr == "localhost" ? "127.0.0.1" : gBrowser.bindAddr.c_str(), &a.sin_addr) != 1) { ::close(s); return -1; }
    if (bind(s, (sockaddr*)&a, sizeof a) != 0 || listen(s, 64) != 0) { ::close(s); return -1; }
    socklen_t len = sizeof a;
    getsockname(s, (sockaddr*)&a, &len);
    std::thread([s] {
        for (;;) {
            int fd = accept(s, nullptr, nullptr);
            if (fd < 0) continue;
            std::thread(serve, fd).detach();
        }
    }).detach();
    return ntohs(a.sin_port);
}
