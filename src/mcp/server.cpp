// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// MCP JSON-RPC server (from anoa-browser src/mcp/mcp_server.cpp) plus the stdio door.

#ifdef _WIN32
#include "../net.hpp"
#include <windows.h>
#endif

#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <thread>

#include "../agent/cli.hpp"
#include "../agent/transport.hpp"
#include "../browser.hpp"
#include "mcp.hpp"

#ifndef _WIN32
int startServer(int port);
#endif

namespace {

enum RpcError { ParseError = -32700, InvalidRequest = -32600, MethodNotFound = -32601, InvalidParams = -32602, ServerError = -32000 };

json errorReply(const json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}
json resultReply(const json& id, const json& result) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}; }

/// A failed command is a result the model should read, not a protocol error.
json toolContent(const std::string& text, bool isError = false) {
    json r = {{"content", json::array({{{"type", "text"}, {"text", text}}})}};
    if (isError) r["isError"] = true;
    return r;
}

std::string trim(std::string s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    while (!s.empty() && isspace((unsigned char)s.front())) s.erase(0, 1);
    return s;
}

const char* kInstructions =
    "A real browser that outlives these calls. snapshot returns refs like @e2 that later calls target; clicks are hit-tested, "
    "so a button under a banner is reported rather than clicked through. Emulation set with browser_set belongs to the tab and "
    "persists. Before driving a page, read the workflow once: browser_skills with what=core (what=commands is the full "
    "reference). It is written for the CLI; each `anoa-engine <verb>` in it is the tool browser_<verb> here.";

}  // namespace

McpServer::McpServer(Connect connect, std::string host, int port, bool selfHosted)
    : connect_(std::move(connect)), host_(std::move(host)), port_(port), selfHosted_(selfHosted) {}

std::string McpServer::handle(const std::string& body, int* httpStatus) {
    auto status = [&](int c) { if (httpStatus) *httpStatus = c; };
    auto req = json::parse(body, nullptr, false);
    if (!req.is_object()) { status(400); return errorReply(nullptr, ParseError, "parse error").dump(); }
    bool note = false;
    json reply = dispatch(req, &note);
    if (note) { status(202); return ""; }
    status(200);
    return reply.dump(-1, ' ', false, json::error_handler_t::replace);
}

json McpServer::dispatch(const json& req, bool* isNotification) {
    std::string method = req.value("method", "");
    json id = req.contains("id") ? req["id"] : json(nullptr);
    *isNotification = !req.contains("id");
    if (method.empty()) return errorReply(id, InvalidRequest, "no method");
    if (method == "initialize")
        return resultReply(id, {{"protocolVersion", protocolVersion()},
                                {"capabilities", {{"tools", json::object()}, {"resources", json::object()}, {"prompts", json::object()}}},
                                {"serverInfo", {{"name", "anoa-engine"}, {"version", kAppVersion}}},
                                {"instructions", kInstructions}});
    if (method == "ping") return resultReply(id, json::object());
    if (startsWith(method, "notifications/")) { *isNotification = true; return json::object(); }
    if (method == "tools/list") {
        json list = json::array();
        for (auto& t : mcpTools()) list.push_back({{"name", t.name}, {"description", t.description}, {"inputSchema", t.inputSchema}});
        return resultReply(id, {{"tools", list}});
    }
    // The workflow guide, for clients that read resources or prompts instead of calling a tool.
    if (method == "resources/list")
        return resultReply(id, {{"resources", json::array({{{"uri", "anoa://skills/core"}, {"name", "core"}, {"mimeType", "text/markdown"},
                                                            {"description", "The workflow: start a browser, snapshot, act by ref."}}})}});
    if (method == "resources/read") {
        auto uri = req.value("params", json::object()).value("uri", "");
        if (uri != "anoa://skills/core") return errorReply(id, InvalidParams, "unknown resource: " + uri);
        return resultReply(id, {{"contents", json::array({{{"uri", uri}, {"mimeType", "text/markdown"}, {"text", skillText("core")}}})}});
    }
    if (method == "prompts/list")
        return resultReply(id, {{"prompts", json::array({{{"name", "anoa-core"}, {"description", "How to drive this browser."}}})}});
    if (method == "prompts/get")
        return resultReply(id, {{"messages", json::array({{{"role", "user"}, {"content", {{"type", "text"}, {"text", skillText("core")}}}}})}});
    if (method == "tools/call") {
        const json params = req.value("params", json::object());
        auto lock = lockFor(params);
        std::lock_guard<std::mutex> lk(*lock);
        json r = callTool(params);
        if (r.contains("__rpcError")) return errorReply(id, r["__rpcError"]["code"], r["__rpcError"]["message"]);
        return resultReply(id, r);
    }
    return errorReply(id, MethodNotFound, "unknown method: " + method);
}

/// The queue a call waits in: its tab's (by the `tab` argument), the active tab's when it names none, or the
/// browser's for what changes the set of tabs. (A call naming a tab and one meaning "the active tab" can meet the
/// same tab from two queues; each still runs in its own session.)
std::shared_ptr<std::mutex> McpServer::lockFor(const json& params) {
    std::string name = params.value("name", "");
    json args = params.value("arguments", json::object());
    std::string key = name == "browser_tab" || name == "browser_close" ? "@browser"
                    : args.is_object() && args.contains("tab") && args["tab"].is_string() && !args["tab"].get<std::string>().empty()
                          ? "tab:" + args["tab"].get<std::string>()
                          : "@active";
    std::lock_guard<std::mutex> lk(locksMu_);
    auto& m = locks_[key];
    if (!m) m = std::make_shared<std::mutex>();
    return m;
}

json McpServer::callTool(const json& params) {
    auto rpcError = [](int code, const std::string& m) { return json{{"__rpcError", {{"code", code}, {"message", m}}}}; };
    std::string name = params.value("name", "");
    const McpTool* tool = mcpToolNamed(name);
    if (!tool) return rpcError(InvalidParams, "unknown tool: " + name);
    json args = params.value("arguments", json::object());
    std::vector<std::string> argv;
    std::string mapError;
    if (!mcpArgvFor(*tool, args, &argv, &mapError)) return rpcError(InvalidParams, mapError);

    // skills answers out of the binary and never needs the browser.
    std::string out, err;
    if (tool->verb == "skills") {
        if (!argv.empty() && argv[0] != "list") argv.insert(argv.begin(), "get");
        int rc = agentSessionRun(nullptr, "skills", argv, false, &out, &err);
        return rc ? toolContent(trim(err), true) : toolContent(trim(out));
    }

    if (tool->verb == "close" && selfHosted_) {
        gBrowser.closeAfterReply = true;
        return toolContent("closed");
    }

    // A fresh attach per call, like each CLI command: "the active tab" is the tab that is active now.
    std::string why;
    auto transport = connect_(&why);
    if (!transport) return rpcError(ServerError, "cannot reach this browser: " + why);
    std::unique_ptr<AgentSession, void (*)(AgentSession*)> session(
        agentSessionOpen(std::move(transport), host_, port_, args.value("tab", ""), &why), agentSessionClose);
    if (!session) return rpcError(ServerError, "cannot reach this browser: " + why);

    // exec reads a file; an MCP call has none, so the script becomes one for the length of the call.
    std::string scratch;
    if (tool->verb == "exec") {
        const char* tmp = getenv("TMPDIR");
        if (!tmp) tmp = getenv("TEMP");
        scratch = std::string(tmp ? tmp : "/tmp") + "/anoa-exec-" + newId() + ".txt";
        std::ofstream f(scratch, std::ios::binary);
        if (!f) return rpcError(ServerError, "no temporary file");
        f << args.value("script", "");
        f.close();
        argv = {scratch};
    }
    int rc = agentSessionRun(session.get(), tool->verb, argv, false, &out, &err);
    if (!scratch.empty()) std::remove(scratch.c_str());
    if (rc != 0) return toolContent(trim(err).empty() ? tool->name + " failed with exit code " + std::to_string(rc) : trim(err), true);
    return toolContent(trim(out).empty() ? "ok" : trim(out));
}

// ---------------- stdio ----------------

/// One thread per request, so parallel tool calls from the host run in parallel; each reply is written whole, as
/// soon as it is ready (JSON-RPC matches them by id). When stdin closes, the calls still running finish first.
static void serveStdio(McpServer& server) {
    std::mutex outMu, doneMu;
    std::condition_variable doneCv;
    int inflight = 0;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (trim(line).empty()) continue;
        { std::lock_guard<std::mutex> lk(doneMu); inflight++; }
        std::thread([&, line] {
            std::string reply = server.handle(line);
            {
                std::lock_guard<std::mutex> lk(outMu);
                if (!reply.empty()) { std::cout << reply << "\n"; std::cout.flush(); }
            }
            if (gBrowser.closeAfterReply) platform::post([] { platform::quit(); });
            { std::lock_guard<std::mutex> lk(doneMu); inflight--; }
            doneCv.notify_all();
        }).detach();
    }
    std::unique_lock<std::mutex> lk(doneMu);
    doneCv.wait(lk, [&] { return inflight == 0; });
}

int runMcpStdio(std::vector<std::string> args, int argc, char** argv) {
    auto take = [&](const std::string& name, const std::string& fallback) {
        for (size_t i = 0; i < args.size(); i++) {
            if (startsWith(args[i], name + "=")) { auto v = args[i].substr(name.size() + 1); args.erase(args.begin() + i); return v; }
            if (args[i] == name && i + 1 < args.size()) { auto v = args[i + 1]; args.erase(args.begin() + i, args.begin() + i + 2); return v; }
        }
        return fallback;
    };
    std::string host = take("--host", "127.0.0.1");
    int port = atoi(take("--port", take("-p", "9222")).c_str());
    std::string token = take("--token", getenv("ANOA_TOKEN") ? getenv("ANOA_TOKEN") : "");
    bool attachOnly = false, headed = false;
    for (auto& a : args) { attachOnly = attachOnly || a == "--attach-only"; headed = headed || a == "--headed"; }

    // A browser is already listening: drive it over its CDP port.
    {
        WebSocketTransport probe;
        std::string why;
        WebSocketTransport::Error kind = WebSocketTransport::Error::None;
        bool up = probe.connect(host, port, token, &why, &kind);
        if (up || kind == WebSocketTransport::Error::Unauthorized || attachOnly) {
            McpServer server([host, port, token](std::string* why) -> std::unique_ptr<AgentTransport> {
                auto t = std::make_unique<WebSocketTransport>();
                if (!t->connect(host, port, token, why)) return nullptr;
                return t;
            }, host, port);
            serveStdio(server);
            return 0;
        }
    }

#ifdef _WIN32
    // Nothing listening: start a headless browser as a child that dies with us (a job object), then attach.
    {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(self) + L"\" --headless --port " + std::to_wstring(port);
        for (int i = 1; i < argc; i++)
            if (startsWith(argv[i], "--user-data-dir=") || startsWith(argv[i], "--download-dir=")) {
                std::string a = argv[i];
                cmd += L" \"" + std::wstring(a.begin(), a.end()) + L"\"";
            }
        if (!token.empty()) cmd += L" --auth-token=" + std::wstring(token.begin(), token.end());
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
        STARTUPINFOW si{sizeof si};
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = si.hStdOutput = INVALID_HANDLE_VALUE;   // stdout belongs to JSON-RPC
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            fprintf(stderr, "anoa-engine mcp: cannot start a browser\n");
            return 1;
        }
        AssignProcessToJobObject(job, pi.hProcess);
        bool up = false;
        for (int i = 0; i < 300 && !up; i++) {
            WebSocketTransport probe;
            std::string why;
            up = probe.connect(host, port, token, &why);
            if (!up) Sleep(100);
        }
        if (!up) { fprintf(stderr, "anoa-engine mcp: the browser did not come up\n"); return 1; }
        McpServer server([host, port, token](std::string* why) -> std::unique_ptr<AgentTransport> {
            auto t = std::make_unique<WebSocketTransport>();
            if (!t->connect(host, port, token, why)) return nullptr;
            return t;
        }, host, port);
        serveStdio(server);
        CloseHandle(job);   // takes the browser with it
        return 0;
    }
#else
    // Nothing listening: this process becomes the browser. The CDP/MCP port is opened too, so shell
    // commands can drive the same browser while the agent does.
    std::string profile;
    for (int i = 1; i < argc; i++) if (startsWith(argv[i], "--user-data-dir=")) profile = argv[i] + 16;
    gBrowser.headless = !headed;
    gBrowser.authToken = token;
    platform::init();
    gBrowser.defaultCtx->store = platform::createStore(true, profile);
    int bound = startServer(port);
    gBrowser.port = bound >= 0 ? bound : port;
    if (bound >= 0) printBanner(headed ? "windowed, for this MCP client" : "headless, for this MCP client");
    Tab* first = gBrowser.newTab("about:blank");
    auto serve = [] {
        std::thread([] {
            McpServer server([](std::string*) -> std::unique_ptr<AgentTransport> { return std::make_unique<InProcessTransport>(); },
                             "127.0.0.1", gBrowser.port, true);
            serveStdio(server);
            // The agent host closed stdin: the browser goes with it.
            platform::post([] { std::_Exit(0); });
        }).detach();
    };
    if (gBrowser.tab(first->id)) serve();
    else first->whenAnnounced.push_back(serve);
    platform::run();
    return 0;
#endif
}

// ---------------- HTTP door (used by server.cpp) ----------------

#ifndef _WIN32
std::string mcpHttp(const std::string& body, int* status) {
    static McpServer server([](std::string*) -> std::unique_ptr<AgentTransport> { return std::make_unique<InProcessTransport>(); },
                            "127.0.0.1", gBrowser.port, true);
    return server.handle(body, status);
}
#endif
