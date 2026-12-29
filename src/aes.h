//
// OpenSSL's ciphers, as far as they are used here.
#pragma once

#include "bytes.h"

#include <openssl/evp.h>

#include <memory>

struct FreeCipher {
    void operator()(EVP_CIPHER_CTX *c) const { EVP_CIPHER_CTX_free(c); }
};
using Cipher = std::unique_ptr<EVP_CIPHER_CTX, FreeCipher>;

inline void Need(int ok) {
    if (ok != 1)
        throw std::runtime_error("the cipher failed");
}

// A whole piece at once; for the modes that keep its length.
inline Bytes Aes(const EVP_CIPHER *mode, bool hide, const Bytes &key, const Bytes &start, const Bytes &m) {
    const Cipher c(EVP_CIPHER_CTX_new());
    Need(EVP_CipherInit_ex(c.get(), mode, nullptr, key.data(), start.data(), hide));
    Bytes out(m.size() + 16);
    int n = 0;
    Need(EVP_CipherUpdate(c.get(), out.data(), &n, m.data(), static_cast<int>(m.size())));
    out.resize(m.size());
    return out;
}
