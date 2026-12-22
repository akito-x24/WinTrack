// Standard Base64 (RFC 4648, with padding), matching Rust's general_purpose::STANDARD.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace wintrack {

inline std::string base64Encode(const uint8_t* data, size_t len) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((len + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < len; i += 3) {
        uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += T[(n >> 18) & 63]; out += T[(n >> 12) & 63]; out += T[(n >> 6) & 63]; out += T[n & 63];
    }
    if (i + 1 == len) {
        uint32_t n = data[i] << 16;
        out += T[(n >> 18) & 63]; out += T[(n >> 12) & 63]; out += "==";
    } else if (i + 2 == len) {
        uint32_t n = (data[i] << 16) | (data[i + 1] << 8);
        out += T[(n >> 18) & 63]; out += T[(n >> 12) & 63]; out += T[(n >> 6) & 63]; out += '=';
    }
    return out;
}
inline std::string base64Encode(const std::vector<uint8_t>& v) { return base64Encode(v.data(), v.size()); }

}  // namespace wintrack
