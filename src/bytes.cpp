#include "bytes.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

std::string Hex(const uint8_t *p, size_t n) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s;
}

static int Digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<Bytes> Unhex(std::string_view s) {
    if (s.size() % 2)
        return std::nullopt;
    Bytes b(s.size() / 2);
    for (size_t i = 0; i < b.size(); i++) {
        const int high = Digit(s[i * 2]), low = Digit(s[i * 2 + 1]);
        if (high < 0 || low < 0)
            return std::nullopt;
        b[i] = static_cast<uint8_t>(high << 4 | low);
    }
    return b;
}

std::string Base64(const Bytes &b) {
    std::string s((b.size() + 2) / 3 * 4 + 1, '\0');
    s.resize(EVP_EncodeBlock(reinterpret_cast<uint8_t *>(s.data()), b.data(), static_cast<int>(b.size())));
    return s;
}

std::optional<Bytes> Unbase64(std::string_view s) {
    if (s.size() % 4)
        return std::nullopt;
    size_t filling = 0;
    while (filling < 2 && filling < s.size() && s[s.size() - 1 - filling] == '=')
        filling++;
    Bytes b(s.size() / 4 * 3 + 1);
    const int n = EVP_DecodeBlock(b.data(), reinterpret_cast<const uint8_t *>(s.data()), static_cast<int>(s.size()));
    if (n < 0)
        return std::nullopt;
    b.resize(n - filling);
    return b;
}

Bytes RandomBytes(size_t n) {
    Bytes b(n);
    if (n && RAND_bytes(b.data(), static_cast<int>(n)) != 1)
        throw std::runtime_error("no random numbers");
    return b;
}

uint32_t Random32() { return Get32(RandomBytes(4).data()); }

Bytes Hmac(const Bytes &key, std::initializer_list<Bytes> parts) {
    Bytes all;
    for (const Bytes &p : parts)
        AddAll(all, p);
    Bytes out(32);
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), all.data(), all.size(), out.data(), nullptr);
    return out;
}

Bytes Sha256(const Bytes &b) {
    Bytes out(32);
    SHA256(b.data(), b.size(), out.data());
    return out;
}
