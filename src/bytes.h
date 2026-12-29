//
// Bytes and what is done to them everywhere here: numbers in network order,
// hex, base64, a keyed hash. And the two ways things go wrong.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using Bytes = std::vector<uint8_t>;

// Something the person can be told: what happened, and what to do about it.
struct Trouble : std::runtime_error {
    explicit Trouble(const std::string &what, std::string todo = "") : std::runtime_error(what), hint(std::move(todo)) {}
    std::string hint;
    bool passing = false;   // it may be otherwise in some seconds
};

// The line broke, or what came over it cannot be read.
struct Broken : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline Bytes ToBytes(std::string_view s) { return Bytes(s.begin(), s.end()); }
inline std::string ToText(const Bytes &b) { return std::string(b.begin(), b.end()); }

inline uint32_t Get16(const uint8_t *p) { return static_cast<uint32_t>(p[0]) << 8 | p[1]; }
inline uint32_t Get32(const uint8_t *p) { return Get16(p) << 16 | Get16(p + 2); }
inline void Set16(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}
inline void Set32(uint8_t *p, uint32_t v) {
    Set16(p, v >> 16);
    Set16(p + 2, v);
}

inline void Add8(Bytes &b, uint32_t v) { b.push_back(static_cast<uint8_t>(v)); }
inline void Add16(Bytes &b, uint32_t v) { b.resize(b.size() + 2); Set16(b.data() + b.size() - 2, v); }
inline void Add32(Bytes &b, uint32_t v) { b.resize(b.size() + 4); Set32(b.data() + b.size() - 4, v); }
inline void AddAll(Bytes &b, const Bytes &more) { b.insert(b.end(), more.begin(), more.end()); }

std::string Hex(const uint8_t *p, size_t n);
inline std::string Hex(const Bytes &b) { return Hex(b.data(), b.size()); }
std::optional<Bytes> Unhex(std::string_view s);
std::string Base64(const Bytes &b);
std::optional<Bytes> Unbase64(std::string_view s);

Bytes RandomBytes(size_t n);
uint32_t Random32();

// HMAC-SHA256 of the parts, one after the other.
Bytes Hmac(const Bytes &key, std::initializer_list<Bytes> parts);
Bytes Sha256(const Bytes &b);

inline int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
constexpr int64_t kMs = 1'000'000;
constexpr int64_t kSecond = 1'000'000'000;
