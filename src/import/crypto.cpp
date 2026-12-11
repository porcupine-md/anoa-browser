// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.

#include "crypto.hpp"

#include <cstdint>
#include <cstring>

#include "../ws.hpp"   // ws::sha1, already there for the WebSocket handshake

namespace cookieimport::crypto {

std::string hmacSha1(const std::string& key, const std::string& msg) {
    std::string k = key.size() > 64 ? ws::sha1(key) : key;
    k.resize(64, '\0');
    std::string ipad(64, '\0'), opad(64, '\0');
    for (int i = 0; i < 64; i++) { ipad[i] = (char)(k[i] ^ 0x36); opad[i] = (char)(k[i] ^ 0x5c); }
    return ws::sha1(opad + ws::sha1(ipad + msg));
}

std::string pbkdf2Sha1(const std::string& password, const std::string& salt, int iterations, size_t length) {
    std::string out;
    for (uint32_t block = 1; out.size() < length; block++) {
        std::string u = hmacSha1(password, salt + std::string{(char)(block >> 24), (char)(block >> 16), (char)(block >> 8), (char)block});
        std::string t = u;
        for (int i = 1; i < iterations; i++) {
            u = hmacSha1(password, u);
            for (size_t j = 0; j < t.size(); j++) t[j] ^= u[j];
        }
        out += t;
    }
    out.resize(length);
    return out;
}

namespace {

// AES-128 (FIPS-197). The S-box is derived rather than tabled: fewer constants to get wrong.
struct Tables {
    uint8_t sbox[256], inv[256];
    Tables() {
        auto rotl = [](uint8_t x, int s) { return (uint8_t)((x << s) | (x >> (8 - s))); };
        uint8_t p = 1, q = 1;
        do {
            p = (uint8_t)(p ^ (p << 1) ^ (p & 0x80 ? 0x1B : 0));   // p * 3
            q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);   // q / 3
            if (q & 0x80) q ^= 0x09;
            sbox[p] = (uint8_t)(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63);
        } while (p != 1);
        sbox[0] = 0x63;
        for (int i = 0; i < 256; i++) inv[sbox[i]] = (uint8_t)i;
    }
};
const Tables& T() { static const Tables t; return t; }

uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ (x & 0x80 ? 0x1B : 0)); }
uint8_t mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (; b; b >>= 1, a = xt(a)) if (b & 1) r ^= a;
    return r;
}

struct Aes128 {
    uint8_t rk[176];
    explicit Aes128(const std::string& key) {
        memcpy(rk, key.data(), 16);
        uint8_t rcon = 1;
        for (int i = 16; i < 176; i += 4) {
            uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
            if (i % 16 == 0) {
                uint8_t f = t[0];
                t[0] = (uint8_t)(T().sbox[t[1]] ^ rcon); t[1] = T().sbox[t[2]]; t[2] = T().sbox[t[3]]; t[3] = T().sbox[f];
                rcon = xt(rcon);
            }
            for (int j = 0; j < 4; j++) rk[i + j] = rk[i - 16 + j] ^ t[j];
        }
    }
    void add(uint8_t* s, int round) const { for (int i = 0; i < 16; i++) s[i] ^= rk[round * 16 + i]; }
    void encrypt(uint8_t* s) const {
        add(s, 0);
        for (int round = 1; round <= 10; round++) {
            uint8_t u[16];
            for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) u[r + 4 * c] = T().sbox[s[r + 4 * ((c + r) % 4)]];
            if (round < 10)
                for (int c = 0; c < 4; c++) {
                    uint8_t* a = u + 4 * c;
                    uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                    a[0] = xt(a0) ^ xt(a1) ^ a1 ^ a2 ^ a3;
                    a[1] = a0 ^ xt(a1) ^ xt(a2) ^ a2 ^ a3;
                    a[2] = a0 ^ a1 ^ xt(a2) ^ xt(a3) ^ a3;
                    a[3] = xt(a0) ^ a0 ^ a1 ^ a2 ^ xt(a3);
                }
            memcpy(s, u, 16);
            add(s, round);
        }
    }
    void decrypt(uint8_t* s) const {
        add(s, 10);
        for (int round = 9; round >= 0; round--) {
            uint8_t u[16];
            for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) u[r + 4 * ((c + r) % 4)] = T().inv[s[r + 4 * c]];
            memcpy(s, u, 16);
            add(s, round);
            if (round > 0)
                for (int c = 0; c < 4; c++) {
                    uint8_t* a = s + 4 * c;
                    uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                    a[0] = mul(a0, 14) ^ mul(a1, 11) ^ mul(a2, 13) ^ mul(a3, 9);
                    a[1] = mul(a0, 9) ^ mul(a1, 14) ^ mul(a2, 11) ^ mul(a3, 13);
                    a[2] = mul(a0, 13) ^ mul(a1, 9) ^ mul(a2, 14) ^ mul(a3, 11);
                    a[3] = mul(a0, 11) ^ mul(a1, 13) ^ mul(a2, 9) ^ mul(a3, 14);
                }
        }
    }
};

}  // namespace

std::optional<std::string> aes128CbcDecrypt(const std::string& key, const std::string& iv, const std::string& data) {
    if (key.size() != 16 || iv.size() != 16 || data.empty() || data.size() % 16) return std::nullopt;
    Aes128 aes(key);
    std::string out(data.size(), '\0');
    uint8_t prev[16];
    memcpy(prev, iv.data(), 16);
    for (size_t off = 0; off < data.size(); off += 16) {
        uint8_t b[16];
        memcpy(b, data.data() + off, 16);
        aes.decrypt(b);
        for (int i = 0; i < 16; i++) out[off + i] = (char)(b[i] ^ prev[i]);
        memcpy(prev, data.data() + off, 16);
    }
    uint8_t pad = (uint8_t)out.back();
    if (pad < 1 || pad > 16) return std::nullopt;
    for (size_t i = out.size() - pad; i < out.size(); i++) if ((uint8_t)out[i] != pad) return std::nullopt;
    out.resize(out.size() - pad);
    return out;
}

std::string aes128CbcEncrypt(const std::string& key, const std::string& iv, const std::string& plain) {
    Aes128 aes(key);
    std::string p = plain;
    p.append(16 - plain.size() % 16, (char)(16 - plain.size() % 16));
    std::string out;
    uint8_t prev[16];
    memcpy(prev, iv.data(), 16);
    for (size_t off = 0; off < p.size(); off += 16) {
        uint8_t b[16];
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)p[off + i] ^ prev[i];
        aes.encrypt(b);
        out.append((const char*)b, 16);
        memcpy(prev, b, 16);
    }
    return out;
}

}  // namespace cookieimport::crypto
