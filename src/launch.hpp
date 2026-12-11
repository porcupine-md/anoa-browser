// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Launch options shared by every command that can become the browser (`anoa`, `anoa mcp`, `anoa terminal`).
// They include anoa v1's names and its config file, so a v1 command line keeps working.
#pragma once

#include "common.hpp"

struct ProxyUrl { std::string scheme, user, pass, host; int port = 0; };

struct LaunchOptions {
    std::string dataDir;            // --user-data-dir / --profile-dir ("" = the platform's data dir)
    std::string profile;            // --profile: a named profile for the default context
    bool ephemeral = false;         // --ephemeral: nothing written to disk
    std::string proxy, proxyBypass; // --proxy (normalized: scheme://[user:pass@]host:port) / --proxy-bypass (a,b,…)
    ProxyUrl proxyUrl;
    int width = 1280, height = 800; // --width / --height: the first window's viewport
    bool widthGiven = false, heightGiven = false;
    std::string config;             // --config
    std::vector<std::string> args;  // the launch flags as --name=value, for a browser started as a child process
};
extern LaunchOptions gLaunch;

/// args[i] a launch flag? Consumes it and its value (i is left on the last word taken) and returns 1; 0 when it is
/// not one; -1 after saying on stderr why it cannot be used (exit 2).
int launchFlag(const std::vector<std::string>& args, size_t& i);
/// After the command line: --config fills what the command line left unset, then the result is checked.
/// 0, or the exit code after a message on stderr.
int launchFinish();
/// The default context's store, as --profile / --ephemeral ask.
void* launchStore();
/// A profile name is a directory name (and a WebView2 ProfileName): no separators, no dot-dot.
bool validProfileName(const std::string& name);
/// --proxy-bypass split into hosts.
std::vector<std::string> proxyBypassHosts();
