// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// How agent commands reach a browser. Commands are written as plain blocking code ("call this CDP
// method, give me the answer"), and a transport decides where the call goes:
//
//   WebSocketTransport  — a CLI process talking to a running anoa-engine over its CDP port.
//   InProcessTransport  — code inside the browser process (MCP) talking to the same dispatcher without a
//                         socket. Must run on a worker thread: it posts to the UI thread and waits.
//
// Both look exactly like a CDP client to the browser, so a command behaves the same through either.
#pragma once

#include <condition_variable>
#include <deque>
#include <mutex>

#include "../common.hpp"

class AgentTransport {
public:
    virtual ~AgentTransport() = default;
    /// One CDP command; blocks until its reply (or timeout / disconnect).
    virtual Result call(const std::string& method, const json& params = json::object(), const std::string& sessionId = "",
                        int timeoutMs = 30000) = 0;
    /// Next CDP event ({"method","params","sessionId"}) received so far or within `timeoutMs`; null on timeout.
    virtual json nextEvent(int timeoutMs) = 0;
};

class WebSocketTransport : public AgentTransport {
public:
    enum class Error { None, Refused, Unauthorized, Protocol };
    ~WebSocketTransport() override;
    /// Connects to ws://host:port/devtools/browser. On failure returns false with `why` and `kind` set.
    bool connect(const std::string& host, int port, const std::string& token, std::string* why, Error* kind = nullptr);
    Result call(const std::string& method, const json& params, const std::string& sessionId, int timeoutMs) override;
    json nextEvent(int timeoutMs) override;

private:
    bool readMessage(json& out, int timeoutMs);
    int fd_ = -1;
    int seq_ = 0;
    std::string buf_, frag_;
    std::deque<json> pending_;   // parsed messages not handed out yet
    std::deque<json> events_;
};

class InProcessTransport : public AgentTransport {
public:
    InProcessTransport();
    ~InProcessTransport() override;
    Result call(const std::string& method, const json& params, const std::string& sessionId, int timeoutMs) override;
    json nextEvent(int timeoutMs) override;

private:
    struct Shared {
        std::mutex mu;
        std::condition_variable cv;
        std::deque<json> inbox;   // replies and events, in arrival order
        int connId = 0;
    };
    std::shared_ptr<Shared> s_ = std::make_shared<Shared>();
    int seq_ = 0;
    std::deque<json> events_;
};
