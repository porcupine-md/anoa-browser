// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// The agent command layer: `anoa open`, `snapshot`, `click @e2`, … Ported from anoa-browser's
// agent_cli (same verbs, flags, output and exit codes). Every command attaches to a browser that is
// already running and leaves it running: the browser is the session, commands are statements against it.
#pragma once

#include <memory>
#include <string>
#include <vector>

class AgentTransport;

enum AgentExit { kOk = 0, kFailed = 1, kUsage = 2, kNoBrowser = 3 };

bool isAgentCommand(const std::string& verb);

/// One CLI invocation: argv after the binary name, verb first. Returns the process exit code.
int runAgentCommand(std::vector<std::string> args);

/// A connection held open across many commands (MCP). Null on failure with `why` set.
struct AgentSession;
AgentSession* agentSessionOpen(std::unique_ptr<AgentTransport> transport, const std::string& host, int port,
                               const std::string& tabId, std::string* why, int* code = nullptr);
void agentSessionClose(AgentSession* s);
/// Runs one verb and captures what it printed. Same exit codes as the CLI.
int agentSessionRun(AgentSession* s, const std::string& verb, std::vector<std::string> args, bool json,
                    std::string* out, std::string* err);

// help.cpp
int runHelp(const std::vector<std::string>& args, std::ostream& out, std::ostream& err);
/// `anoa <verb> --help`: the help group that documents the verb, with no browser needed.
int runVerbHelp(const std::string& verb, std::ostream& out, std::ostream& err);
int runSkills(const std::vector<std::string>& args, std::ostream& out, std::ostream& err);
const char* skillText(const std::string& name);
