// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// The few socket calls the server and the CDP client need, on POSIX and Winsock.
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
inline constexpr sock_t kBadSock = INVALID_SOCKET;
inline int netPoll(pollfd* p, int n, int ms) { return WSAPoll(p, (ULONG)n, ms); }
inline void netClose(sock_t s) { closesocket(s); }
inline void netShutdown(sock_t s) { shutdown(s, SD_BOTH); }
inline void netInit() {
    static bool once = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    (void)once;
}
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
inline constexpr sock_t kBadSock = -1;
inline int netPoll(pollfd* p, int n, int ms) { return poll(p, (nfds_t)n, ms); }
inline void netClose(sock_t s) { ::close(s); }
inline void netShutdown(sock_t s) { shutdown(s, SHUT_RDWR); }
inline void netInit() {}
#endif

#include <cstdint>
#include <string>

/// TCP connect to host:port (any address family). kBadSock on failure.
inline sock_t netConnect(const std::string& host, int port) {
    netInit();
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return kBadSock;
    sock_t fd = kBadSock;
    for (addrinfo* a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd == kBadSock) continue;
        if (::connect(fd, a->ai_addr, (int)a->ai_addrlen) == 0) break;
        netClose(fd);
        fd = kBadSock;
    }
    freeaddrinfo(res);
#ifdef SO_NOSIGPIPE
    if (fd != kBadSock) { int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#endif
    return fd;
}

inline bool netSendAll(sock_t fd, const std::string& d) {
    size_t off = 0;
    while (off < d.size()) {
        int n = (int)::send(fd, d.data() + off, (int)(d.size() - off), 0);
        if (n <= 0) return false;
        off += n;
    }
    return true;
}

/// This machine's main IPv4 address (the one its default route leaves from), or "" when there is none. A UDP
/// "connect" only picks the route; nothing is sent.
inline std::string netPrimaryIPv4() {
    netInit();
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == kBadSock) return "";
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);   // TEST-NET-1: never answered, only routed
    std::string ip;
    if (::connect(s, (sockaddr*)&a, sizeof a) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof me;
        char buf[INET_ADDRSTRLEN] = {0};
        if (getsockname(s, (sockaddr*)&me, &len) == 0 && inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf)) ip = buf;
    }
    netClose(s);
    return ip == "0.0.0.0" ? "" : ip;
}

/// Bind addr:port (0 = any free port; IPv4) and listen. Returns the socket and sets `bound`.
inline sock_t netListen(int port, int* bound, const std::string& addr = "127.0.0.1") {
    netInit();
    sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, addr == "localhost" ? "127.0.0.1" : addr.c_str(), &a.sin_addr) != 1) { netClose(s); return kBadSock; }
    if (bind(s, (sockaddr*)&a, sizeof a) != 0 || listen(s, 64) != 0) { netClose(s); return kBadSock; }
    socklen_t len = sizeof a;
    getsockname(s, (sockaddr*)&a, &len);
    if (bound) *bound = ntohs(a.sin_port);
    return s;
}
