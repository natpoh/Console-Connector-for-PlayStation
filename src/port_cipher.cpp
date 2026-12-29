// The cipher of the older PS4 systems is after ps4-remote-play, Copyright (c) 2018 Pierre
// Bourdon, Apache License 2.0; rewritten and changed. licenses/THIRD-PARTY.txt.
#include "port_cipher.h"

#include "aes.h"

Bytes PortCipher::Start(uint64_t number) const {
    Bytes n;
    Add32(n, static_cast<uint32_t>(number >> 32));
    Add32(n, static_cast<uint32_t>(number));
    Bytes h = Hmac(FixedKeys::One(std::string(m_d.keys) + ".start"), {salt, n});
    h.resize(16);
    return h;
}

Bytes PortCipher::Encrypt(uint64_t number, const Bytes &m) const { return Aes(EVP_aes_128_cfb128(), true, key, Start(number), m); }
Bytes PortCipher::Decrypt(uint64_t number, const Bytes &m) const { return Aes(EVP_aes_128_cfb128(), false, key, Start(number), m); }
Bytes PortCipher::HideLaunch(const Bytes &m) const { return Aes(EVP_aes_128_ofb(), true, key, Start(0), m); }

PortCipher PortCipher::ForSession(const Dialect &d, const Bytes &nonce, const Bytes &rpKey) {
    Bytes key(16), salt(16);
    const std::string names = d.keys;
    const Bytes &a = d.old ? FixedKeys::One("ps4_old.mask_a") : FixedKeys::Table(names + ".session_salt")[nonce.at(0) / 8];
    const Bytes &b = d.old ? FixedKeys::One("ps4_old.mask_b") : FixedKeys::Table(names + ".session_key")[nonce.at(7) / 8];
    for (int i = 0; i < 16; i++) {
        const int n = nonce.at(i), r = rpKey.at(i);
        if (d.old) {
            key[i] = static_cast<uint8_t>((r - i + 0x34) ^ b[i] ^ n);
            salt[i] = static_cast<uint8_t>((n - i - 0x27) ^ a[i]);
        } else if (d.ps5) {
            key[i] = static_cast<uint8_t>((r + 0x18 + i) ^ n ^ b[i]);
            salt[i] = static_cast<uint8_t>((n - 0x2d - i) ^ a[i]);
        } else {
            key[i] = static_cast<uint8_t>(((r ^ b[i]) + 0x21 + i) ^ n);
            salt[i] = static_cast<uint8_t>((n + 0x36 + i) ^ a[i]);
        }
    }
    return PortCipher(d, key, salt);
}
