// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Minimal HTTP + WebSocket server for the DevTools endpoint (POSIX sockets, macOS/Linux).
// Bound to 127.0.0.1 with the same Host/Origin checks Chrome does. Socket I/O runs on worker
// threads; all browser state is touched on the UI thread via platform::post.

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

namespace {

// ---- SHA-1 (WebSocket accept key only) ----
std::string sha1(const std::string& msg) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string m = msg;
    uint64_t bits = (uint64_t)msg.size() * 8;
    m += (char)0x80;
    while (m.size() % 64 != 56) m += (char)0;
    for (int i = 7; i >= 0; i--) m += (char)(bits >> (i * 8));
    auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint8_t)m[off + i * 4] << 24 | (uint8_t)m[off + i * 4 + 1] << 16 | (uint8_t)m[off + i * 4 + 2] << 8 | (uint8_t)m[off + i * 4 + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t tmp = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::string out;
    for (auto v : h) for (int i = 3; i >= 0; i--) out += (char)(v >> (i * 8));
    return out;
}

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
        if (closed) return;
        std::string f(1, (char)(0x80 | op));
        size_t n = payload.size();
        if (n < 126) f += (char)n;
        else if (n < 65536) { f += (char)126; f += (char)(n >> 8); f += (char)(n & 0xff); }
        else { f += (char)127; for (int i = 7; i >= 0; i--) f += (char)((uint64_t)n >> (i * 8)); }
        f += payload;
        writeAll(f);
    }
    void close() {
        if (closed.exchange(true)) return;
        ::shutdown(fd, SHUT_RDWR);
    }
};

void respond(Client& c, int code, const std::string& body, const std::string& type = "application/json; charset=UTF-8") {
    const char* reason = code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : "Internal Server Error";
    c.writeAll("HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\nContent-Type: " + type + "\r\nContent-Length: " +
               std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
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
                                     {"WebKit-Version", ""}, {"webSocketDebuggerUrl", "ws://" + host + "/devtools/browser/" + gBrowser.id}}.dump());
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
        ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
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
    if (!isLocalHost(host)) { respond(*c, 500, "Host header is specified and is not an IP address or localhost.", "text/plain"); ::close(fd); return; }

    std::string upgrade = h["upgrade"];
    for (auto& ch : upgrade) ch = (char)tolower(ch);
    if (upgrade != "websocket") {
        platform::post([c, path, query, host] { http(c, path, query, host); });
        // The UI thread answers and shuts the socket down; wait for that before closing the fd.
        while (::recv(fd, tmp, sizeof tmp, 0) > 0) {}
        ::close(fd);
        return;
    }
    if (h.count("origin") && !gBrowser.allowOrigins.count("*") && !gBrowser.allowOrigins.count(h["origin"])) {
        auto o = h["origin"];
        respond(*c, 403, "Rejected an incoming WebSocket connection from the " + o + " origin. Use the command line flag --remote-allow-origins=" + o +
                         " to allow connections from this origin or --remote-allow-origins=* to allow all origins.", "text/plain");
        ::close(fd);
        return;
    }
    std::string pageTab;
    if (startsWith(path, "/devtools/page/")) pageTab = path.substr(15);
    else if (!startsWith(path, "/devtools/browser")) { respond(*c, 404, "Not found", "text/plain"); ::close(fd); return; }

    std::string accept = base64(sha1(h["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    c->writeAll("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n");
    platform::post([c, pageTab] {
        if (!pageTab.empty() && !gBrowser.tab(pageTab)) return c->close();
        auto conn = gBrowser.addConn([c](const std::string& s) { DLOG("<- %.400s\n", s.c_str()); c->sendFrame(0x1, s); }, [c] { c->close(); }, pageTab);
        c->connId = conn->id;
    });

    // ---- WebSocket frames (RFC 6455) ----
    std::string frag;
    while (!c->closed) {
        while (buf.size() >= 2) {
            uint8_t b0 = buf[0], b1 = buf[1];
            uint64_t len = b1 & 0x7f;
            size_t off = 2;
            if (len == 126) { if (buf.size() < 4) break; len = (uint8_t)buf[2] << 8 | (uint8_t)buf[3]; off = 4; }
            else if (len == 127) { if (buf.size() < 10) break; len = 0; for (int i = 2; i < 10; i++) len = len << 8 | (uint8_t)buf[i]; off = 10; }
            bool masked = b1 & 0x80;
            if (buf.size() < off + (masked ? 4 : 0) + len) break;
            uint8_t mask[4] = {0, 0, 0, 0};
            if (masked) { memcpy(mask, buf.data() + off, 4); off += 4; }
            std::string payload = buf.substr(off, len);
            if (masked) for (size_t i = 0; i < payload.size(); i++) payload[i] ^= mask[i & 3];
            buf.erase(0, off + len);
            switch (b0 & 0x0f) {
            case 0: case 1:
                frag += payload;
                if (b0 & 0x80) {
                    DLOG("-> %.400s\n", frag.c_str());
                    platform::post([c, text = std::move(frag)] {
                        auto it = gBrowser.conns.find(c->connId);
                        if (it != gBrowser.conns.end()) it->second->handle(text);
                    });
                    frag.clear();
                }
                break;
            case 8: c->close(); break;
            case 9: c->sendFrame(0xA, payload); break;
            default: break;
            }
        }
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
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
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
