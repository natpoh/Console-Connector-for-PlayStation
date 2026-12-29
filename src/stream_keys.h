//
// The stream's keys: their agreement, its long key stream and the check values
// of its datagrams. PROTOCOL.md, 9.
#pragma once

#include "aes.h"

#include <openssl/ec.h>

// Key agreement on the curve secp256k1. The keys live for one stream.
class KeyPair {
public:
    KeyPair();
    explicit KeyPair(const Bytes &secret);

    Bytes Public() const;                     // 65 bytes, uncompressed
    Bytes With(const Bytes &other) const;     // the shared x; throws Broken where `other` is no point of the curve

private:
    struct Free {
        void operator()(EC_GROUP *g) const { EC_GROUP_free(g); }
        void operator()(EC_POINT *p) const { EC_POINT_free(p); }
        void operator()(BIGNUM *n) const { BN_clear_free(n); }
    };
    std::unique_ptr<EC_GROUP, Free> m_curve;
    std::unique_ptr<BIGNUM, Free> m_secret;
};

// One direction of the stream. Positions are bytes in its key stream. Not for
// two threads at once.
class WayKeys {
public:
    WayKeys(const Bytes &shared, const Bytes &own, int direction);

    // Hides or shows `length` bytes: the content of the datagram at `position`.
    void Turn(uint64_t position, uint8_t *b, size_t length) { Xor(position + 16, b, length); }
    // The check value of a datagram whose own place for it holds zeros.
    uint32_t Check(uint64_t position, const uint8_t *m, size_t length);

    void Xor(uint64_t position, uint8_t *b, size_t length);
    Bytes CheckKey(uint64_t position) const { return CheckKeyOf(Stretch(position)); }
    const Bytes &Key() const { return m_key; }
    const Bytes &Start() const { return m_start; }

private:
    static uint64_t Stretch(uint64_t position) { return position == 0 ? 0 : (position - 1) / 45'000; }
    static Bytes Fold(const Bytes &b);
    Bytes CheckKeyOf(uint64_t n) const;
    void StartPlus(uint64_t n, uint8_t *to) const;   // the starting vector, n further on: lowest byte first

    Bytes m_key, m_start, m_first;
    Cipher m_aes;
    Bytes m_blocks, m_stream;
    // The last two: datagrams come out of order round a change.
    struct Checker {
        uint64_t stretch;
        Cipher gcm;
    };
    std::vector<Checker> m_checkers;
};

// The full position of a datagram that carries only its low 32 bits.
class Positions {
public:
    uint64_t Of(uint32_t low) const {
        const int64_t p = static_cast<int64_t>(m_last) + static_cast<int32_t>(low - static_cast<uint32_t>(m_last));
        return static_cast<uint64_t>(p < 0 ? p + (int64_t{1} << 32) : p);
    }
    void Accepted(uint64_t position) { if (position > m_last) m_last = position; }

private:
    uint64_t m_last = 0;
};
