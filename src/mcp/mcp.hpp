// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// MCP: every agent command as a tool, ported from anoa-browser (src/mcp). Tool names (`browser_*`),
// schemas and argv mapping match anoa-browser so agent configs and prompts carry over.
//
// Two doors to the same server:
//   - Streamable HTTP: POST /mcp on the browser's own port (one JSON-RPC message in, one out; no SSE).
//   - stdio: `anoa-engine mcp`, newline-delimited JSON-RPC, for agent hosts that spawn a process.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>

#include "../common.hpp"

class AgentTransport;

struct McpTool {
    std::string name, verb, description;
    json inputSchema;
    std::vector<std::string> positional;   // schema properties, in argv order
    std::vector<std::string> fixed;        // prepended before the positionals
    std::vector<std::pair<std::string, std::string>> flags;   // property -> flag
};

const std::vector<McpTool>& mcpTools();
const McpTool* mcpToolNamed(const std::string& name);
/// Arguments object -> argv. False with `error` set when a required property is missing.
bool mcpArgvFor(const McpTool& tool, const json& args, std::vector<std::string>* argv, std::string* error);

class McpServer {
public:
    /// `connect` opens a fresh transport to the browser for each tool call (so "the active tab" is the
    /// tab that is active now). Returns null with `why` set when the browser cannot be reached.
    using Connect = std::function<std::unique_ptr<AgentTransport>(std::string* why)>;
    /// `selfHosted`: the server runs inside the browser it drives, so browser_close has to answer before the
    /// process goes (the door that sent the reply quits it, see Browser::closeAfterReply).
    McpServer(Connect connect, std::string host, int port, bool selfHosted = false);

    /// One JSON-RPC message in; the reply, or empty for a notification.
    std::string handle(const std::string& body, int* httpStatus = nullptr);
    static const char* protocolVersion() { return "2025-06-18"; }

private:
    json dispatch(const json& req, bool* isNotification);
    json callTool(const json& params);
    Connect connect_;
    std::string host_;
    int port_;
    bool selfHosted_;
    // Calls on one tab queue behind each other (a click, then the snapshot after it); calls on different tabs run side
    // by side — an agent issuing parallel tool calls, one per tab, gets them in parallel.
    std::mutex locksMu_;
    std::map<std::string, std::shared_ptr<std::mutex>> locks_;
    std::shared_ptr<std::mutex> lockFor(const json& params);
};

/// `anoa-engine mcp [--port N] [--host H] [--token T]`: MCP over stdio. Attaches to a running browser, or
/// starts a headless one in this process when none is listening.
int runMcpStdio(std::vector<std::string> args, int argc, char** argv);
