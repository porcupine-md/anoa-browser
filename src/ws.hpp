// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// WebSocket (RFC 6455) pieces shared by the server and the client: accept key, framing, parsing.
#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <random>
#include <string>

#include "common.hpp"

namespace ws {

inline std::string sha1(const std::string& msg) {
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

inline std::string acceptKey(const std::string& key) { return base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11")); }

/// One complete frame. Clients must mask, servers must not.
inline std::string frame(uint8_t op, const std::string& payload, bool mask) {
    std::string f(1, (char)(0x80 | op));
    size_t n = payload.size();
    uint8_t m = mask ? 0x80 : 0;
    if (n < 126) f += (char)(m | n);
    else if (n < 65536) { f += (char)(m | 126); f += (char)(n >> 8); f += (char)(n & 0xff); }
    else { f += (char)(m | 127); for (int i = 7; i >= 0; i--) f += (char)((uint64_t)n >> (i * 8)); }
    if (!mask) return f + payload;
    static thread_local std::mt19937 rng{std::random_device{}()};
    uint8_t key[4];
    for (auto& k : key) k = (uint8_t)rng();
    f.append((const char*)key, 4);
    for (size_t i = 0; i < n; i++) f += (char)(payload[i] ^ key[i & 3]);
    return f;
}

/// Consume every complete frame at the front of `buf`; `onMessage(opcode, payload)` gets whole messages
/// (continuations joined into `frag`). Control frames are passed through with their own opcode.
inline void parse(std::string& buf, std::string& frag, const std::function<void(int, std::string)>& onMessage) {
    while (buf.size() >= 2) {
        uint8_t b0 = buf[0], b1 = buf[1];
        uint64_t len = b1 & 0x7f;
        size_t off = 2;
        if (len == 126) { if (buf.size() < 4) return; len = (uint8_t)buf[2] << 8 | (uint8_t)buf[3]; off = 4; }
        else if (len == 127) { if (buf.size() < 10) return; len = 0; for (int i = 2; i < 10; i++) len = len << 8 | (uint8_t)buf[i]; off = 10; }
        bool masked = b1 & 0x80;
        if (buf.size() < off + (masked ? 4 : 0) + len) return;
        uint8_t key[4] = {0, 0, 0, 0};
        if (masked) { memcpy(key, buf.data() + off, 4); off += 4; }
        std::string payload = buf.substr(off, len);
        if (masked) for (size_t i = 0; i < payload.size(); i++) payload[i] ^= key[i & 3];
        buf.erase(0, off + len);
        int op = b0 & 0x0f;
        if (op == 0 || op == 1) {
            frag += payload;
            if (b0 & 0x80) { onMessage(1, std::move(frag)); frag.clear(); }
        } else {
            onMessage(op, std::move(payload));
        }
    }
}

}  // namespace ws
