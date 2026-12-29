//
// What hides everything on the console's port 9295: AES-128 in CFB mode, each
// piece with a start of its own, made of the salt and the piece's number.
// PROTOCOL.md, 4 and 6.
#pragma once

#include "dialect.h"

class PortCipher {
public:
    PortCipher(const Dialect &d, Bytes key, Bytes salt) : m_d(d), key(std::move(key)), salt(std::move(salt)) {}

    // For a session: of the console's nonce and the pairing's secret.
    static PortCipher ForSession(const Dialect &d, const Bytes &nonce, const Bytes &rpKey);

    Bytes Encrypt(uint64_t number, const Bytes &m) const;
    Bytes Decrypt(uint64_t number, const Bytes &m) const;
    // The launch text goes hidden another way. PROTOCOL.md, 8.
    Bytes HideLaunch(const Bytes &m) const;

private:
    Bytes Start(uint64_t number) const;
    const Dialect &m_d;

public:
    const Bytes key, salt;
};
