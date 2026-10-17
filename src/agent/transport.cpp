// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.

#include "transport.hpp"

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <future>

#include "../browser.hpp"
#include "../ws.hpp"

using Clock = std::chrono::steady_clock;

static int msLeft(Clock::time_point deadline) {
    return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count());
}

// ---------------- WebSocketTransport ----------------

WebSocketTransport::~WebSocketTransport() {
    if (fd_ >= 0) ::close(fd_);
}

bool WebSocketTransport::connect(const std::string& host, int port, const std::string& token, std::string* why, Error* kind) {
    auto fail = [&](Error k, const std::string& m) {
        if (why) *why = m;
        if (kind) *kind = k;
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
        return false;
    };
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
        return fail(Error::Refused, "cannot resolve " + host);
    for (addrinfo* a = res; a; a = a->ai_next) {
        fd_ = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd_ < 0) continue;
        if (::connect(fd_, a->ai_addr, a->ai_addrlen) == 0) break;
        ::close(fd_);
        fd_ = -1;
    }
    freeaddrinfo(res);
    if (fd_ < 0) return fail(Error::Refused, "no browser is listening on " + host + ":" + std::to_string(port));
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif

    std::string key = base64(newId().substr(0, 16));
    std::string req = "GET /devtools/browser HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key + "\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
    req += "\r\n";
    if (::send(fd_, req.data(), req.size(), 0) != (ssize_t)req.size()) return fail(Error::Protocol, "handshake write failed");

    auto deadline = Clock::now() + std::chrono::seconds(10);
    size_t end;
    char tmp[16384];
    while ((end = buf_.find("\r\n\r\n")) == std::string::npos) {
        pollfd p{fd_, POLLIN, 0};
        if (poll(&p, 1, msLeft(deadline)) <= 0) return fail(Error::Protocol, "handshake timed out");
        ssize_t n = ::recv(fd_, tmp, sizeof tmp, 0);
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

bool WebSocketTransport::readMessage(json& out, int timeoutMs) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    char tmp[65536];
    for (;;) {
        bool closed = false;
        ws::parse(buf_, frag_, [&](int op, std::string payload) {
            if (op == 1) {
                auto m = json::parse(payload, nullptr, false);
                if (m.is_object()) pending_.push_back(std::move(m));
            } else if (op == 8) closed = true;
            else if (op == 9) { auto f = ws::frame(0xA, payload, true); ::send(fd_, f.data(), f.size(), 0); }
        });
        if (!pending_.empty()) { out = std::move(pending_.front()); pending_.pop_front(); return true; }
        if (closed) return false;
        pollfd p{fd_, POLLIN, 0};
        if (poll(&p, 1, msLeft(deadline)) <= 0) return false;
        ssize_t n = ::recv(fd_, tmp, sizeof tmp, 0);
        if (n <= 0) return false;
        buf_.append(tmp, n);
    }
}

Result WebSocketTransport::call(const std::string& method, const json& params, const std::string& sessionId, int timeoutMs) {
    if (fd_ < 0) return Result::Err("not connected");
    int id = ++seq_;
    json m = {{"id", id}, {"method", method}, {"params", params}};
    if (!sessionId.empty()) m["sessionId"] = sessionId;
    auto f = ws::frame(0x1, m.dump(), true);
    if (::send(fd_, f.data(), f.size(), 0) != (ssize_t)f.size()) return Result::Err("connection lost");
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        json msg;
        if (!readMessage(msg, msLeft(deadline))) return Result::Err(Clock::now() >= deadline ? method + " timed out" : "connection lost");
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
