// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.

#include "transport.hpp"

#include <chrono>
#include <future>

#include "../browser.hpp"
#include "../net.hpp"
#include "../ws.hpp"

using Clock = std::chrono::steady_clock;

static int msLeft(Clock::time_point deadline) {
    return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count());
}

// ---------------- WsClient ----------------

WsClient::~WsClient() { close(); }

void WsClient::close() {
    if (fd_ >= 0) { netClose((sock_t)fd_); fd_ = -1; }
    closed_ = true;
}

bool WsClient::connect(const std::string& host, int port, const std::string& path, const std::string& token, std::string* why, Error* kind) {
    auto fail = [&](Error k, const std::string& m) {
        if (why) *why = m;
        if (kind) *kind = k;
        close();
        return false;
    };
    sock_t fd = netConnect(host, port);
    if (fd == kBadSock) return fail(Error::Refused, "no browser is listening on " + host + ":" + std::to_string(port));
    fd_ = (long long)fd;
    closed_ = false;
    std::string key = base64(newId().substr(0, 16));
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key + "\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
    req += "\r\n";
    if (!netSendAll(fd, req)) return fail(Error::Protocol, "handshake write failed");

    auto deadline = Clock::now() + std::chrono::seconds(10);
    size_t end;
    char tmp[16384];
    while ((end = buf_.find("\r\n\r\n")) == std::string::npos) {
        pollfd p{fd, POLLIN, 0};
        if (netPoll(&p, 1, msLeft(deadline)) <= 0) return fail(Error::Protocol, "handshake timed out");
        int n = (int)::recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) return fail(Error::Protocol, "connection closed during handshake");
        buf_.append(tmp, n);
    }
    std::string head = buf_.substr(0, end);
    buf_.erase(0, end + 4);
    if (head.find(" 401 ") != std::string::npos) return fail(Error::Unauthorized, "the browser requires a token (--token)");
    if (head.find(" 101 ") == std::string::npos) return fail(Error::Protocol, "unexpected handshake reply: " + head.substr(0, head.find("\r\n")));
    if (head.find(ws::acceptKey(key)) == std::string::npos) return fail(Error::Protocol, "bad Sec-WebSocket-Accept");
    return true;
}

bool WsClient::send(const std::string& text) {
    if (fd_ < 0) return false;
    std::lock_guard<std::mutex> lk(wmu_);
    return netSendAll((sock_t)fd_, ws::frame(0x1, text, true));
}

bool WsClient::recv(std::string& out, int timeoutMs) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    char tmp[65536];
    for (;;) {
        if (!pending_.empty()) { out = std::move(pending_.front()); pending_.pop_front(); return true; }
        if (fd_ < 0) return false;
        bool gotClose = false;
        ws::parse(buf_, frag_, [&](int op, std::string payload) {
            if (op == 1) pending_.push_back(std::move(payload));
            else if (op == 8) gotClose = true;
            else if (op == 9) { std::lock_guard<std::mutex> lk(wmu_); netSendAll((sock_t)fd_, ws::frame(0xA, payload, true)); }
        });
        if (!pending_.empty()) continue;
        if (gotClose) { close(); return false; }
        pollfd p{(sock_t)fd_, POLLIN, 0};
        int left = msLeft(deadline);
        if (netPoll(&p, 1, left) <= 0) return false;
        int n = (int)::recv((sock_t)fd_, tmp, sizeof tmp, 0);
        if (n <= 0) { close(); return false; }
        buf_.append(tmp, n);
    }
}

// ---------------- WebSocketTransport ----------------

bool WebSocketTransport::connect(const std::string& host, int port, const std::string& token, std::string* why, Error* kind) {
    return ws_.connect(host, port, "/devtools/browser", token, why, kind);
}

bool WebSocketTransport::connectPath(const std::string& host, int port, const std::string& path, const std::string& token,
                                     std::string* why, Error* kind) {
    return ws_.connect(host, port, path, token, why, kind);
}

bool WebSocketTransport::readMessage(json& out, int timeoutMs) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string text;
    while (ws_.recv(text, msLeft(deadline))) {
        out = json::parse(text, nullptr, false);
        if (out.is_object()) return true;
    }
    return false;
}

Result WebSocketTransport::call(const std::string& method, const json& params, const std::string& sessionId, int timeoutMs) {
    int id = ++seq_;
    json m = {{"id", id}, {"method", method}, {"params", params}};
    if (!sessionId.empty()) m["sessionId"] = sessionId;
    if (!ws_.send(m.dump())) return Result::Err("connection lost");
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        json msg;
        if (!readMessage(msg, msLeft(deadline))) return Result::Err(ws_.closed() ? "connection lost" : method + " timed out");
        if (msg.contains("id") && msg["id"] == id) {
            if (msg.contains("error")) return Result::Err(msg["error"].value("message", "error"), msg["error"].value("code", -32000));
            return Result::Ok(msg.value("result", json::object()));
        }
        if (msg.contains("method")) events_.push_back(std::move(msg));
    }
}

json WebSocketTransport::nextEvent(int timeoutMs) {
    if (!events_.empty()) { json e = std::move(events_.front()); events_.pop_front(); return e; }
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        json msg;
        if (!readMessage(msg, msLeft(deadline))) return nullptr;
        if (msg.contains("method")) return msg;
    }
}

// ---------------- InProcessTransport ----------------

InProcessTransport::InProcessTransport() {
    auto s = s_;
    std::promise<void> ready;
    platform::post([s, &ready] {
        auto conn = gBrowser.addConn([s](const std::string& text) {
            auto m = json::parse(text, nullptr, false);
            std::lock_guard<std::mutex> lk(s->mu);
            s->inbox.push_back(std::move(m));
            s->cv.notify_all();
        }, [] {}, "");
        s->connId = conn->id;
        ready.set_value();
    });
    ready.get_future().wait();
}

InProcessTransport::~InProcessTransport() {
    int id = s_->connId;
    platform::post([id] { gBrowser.connClosed(id); });
}

Result InProcessTransport::call(const std::string& method, const json& params, const std::string& sessionId, int timeoutMs) {
    int id = ++seq_;
    json m = {{"id", id}, {"method", method}, {"params", params}};
    if (!sessionId.empty()) m["sessionId"] = sessionId;
    int connId = s_->connId;
    platform::post([connId, text = m.dump()] {
        auto it = gBrowser.conns.find(connId);
        if (it != gBrowser.conns.end()) it->second->handle(text);
    });
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock<std::mutex> lk(s_->mu);
    for (;;) {
        while (!s_->inbox.empty()) {
            json msg = std::move(s_->inbox.front());
            s_->inbox.pop_front();
            if (msg.contains("id") && msg["id"] == id) {
                if (msg.contains("error")) return Result::Err(msg["error"].value("message", "error"), msg["error"].value("code", -32000));
                return Result::Ok(msg.value("result", json::object()));
            }
            if (msg.contains("method")) events_.push_back(std::move(msg));
        }
        if (s_->cv.wait_until(lk, deadline) == std::cv_status::timeout && s_->inbox.empty()) return Result::Err(method + " timed out");
    }
}

json InProcessTransport::nextEvent(int timeoutMs) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock<std::mutex> lk(s_->mu);
    for (;;) {
        if (!events_.empty()) { json e = std::move(events_.front()); events_.pop_front(); return e; }
        while (!s_->inbox.empty()) {
            json msg = std::move(s_->inbox.front());
            s_->inbox.pop_front();
            if (msg.contains("method")) return msg;   // stray replies (timed-out calls) are dropped
        }
        if (s_->cv.wait_until(lk, deadline) == std::cv_status::timeout && s_->inbox.empty()) return nullptr;
    }
}
