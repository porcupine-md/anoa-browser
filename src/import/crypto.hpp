// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// The little crypto Chrome's Linux cookie store needs (PBKDF2-HMAC-SHA1, AES-128-CBC), self-contained so the
// Linux build links no crypto library. macOS uses CommonCrypto and Windows BCrypt instead (chrome_crypt.cpp).
#pragma once

#include <optional>
#include <string>

namespace cookieimport::crypto {

std::string hmacSha1(const std::string& key, const std::string& msg);
std::string pbkdf2Sha1(const std::string& password, const std::string& salt, int iterations, size_t length);
/// AES-128-CBC with PKCS#7 padding. Decrypt returns nothing when the padding is wrong — the usual sign of a wrong key.
std::optional<std::string> aes128CbcDecrypt(const std::string& key, const std::string& iv, const std::string& data);
std::string aes128CbcEncrypt(const std::string& key, const std::string& iv, const std::string& plain);   // tests build fixtures with it

}  // namespace cookieimport::crypto
