#include "stream_keys.h"

#include <openssl/obj_mac.h>

KeyPair::KeyPair() : m_curve(EC_GROUP_new_by_curve_name(NID_secp256k1)), m_secret(BN_new()) {
    do
        Need(BN_priv_rand_range(m_secret.get(), EC_GROUP_get0_order(m_curve.get())));
    while (BN_is_zero(m_secret.get()));
}

KeyPair::KeyPair(const Bytes &secret)
    : m_curve(EC_GROUP_new_by_curve_name(NID_secp256k1)), m_secret(BN_bin2bn(secret.data(), static_cast<int>(secret.size()), nullptr)) {}

Bytes KeyPair::Public() const {
    const std::unique_ptr<EC_POINT, Free> p(EC_POINT_new(m_curve.get()));
    Need(EC_POINT_mul(m_curve.get(), p.get(), m_secret.get(), nullptr, nullptr, nullptr));
    Bytes b(65);
    if (EC_POINT_point2oct(m_curve.get(), p.get(), POINT_CONVERSION_UNCOMPRESSED, b.data(), b.size(), nullptr) != b.size())
        throw std::runtime_error("no public key");
    return b;
}

Bytes KeyPair::With(const Bytes &other) const {
    const std::unique_ptr<EC_POINT, Free> theirs(EC_POINT_new(m_curve.get())), shared(EC_POINT_new(m_curve.get()));
    // (that it lies on the curve is looked at in here)
    if (other.size() != 65 || other[0] != 4 || EC_POINT_oct2point(m_curve.get(), theirs.get(), other.data(), other.size(), nullptr) != 1)
        throw Broken("a public key that is none");
    Need(EC_POINT_mul(m_curve.get(), shared.get(), nullptr, theirs.get(), m_secret.get(), nullptr));
    const std::unique_ptr<BIGNUM, Free> x(BN_new());
    Need(EC_POINT_get_affine_coordinates(m_curve.get(), shared.get(), x.get(), nullptr, nullptr));
    Bytes b(32);
    BN_bn2binpad(x.get(), b.data(), 32);
    return b;
}

static uint64_t Little64(const uint8_t *p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

WayKeys::WayKeys(const Bytes &shared, const Bytes &own, int direction) : m_aes(EVP_CIPHER_CTX_new()) {
    const Bytes all = Hmac(shared, {{1, static_cast<uint8_t>(direction), 0}, own, {1, 0}});
    m_key.assign(all.begin(), all.begin() + 16);
    m_start.assign(all.begin() + 16, all.end());
    m_first = Fold(all);
    Need(EVP_EncryptInit_ex(m_aes.get(), EVP_aes_128_ecb(), nullptr, m_key.data(), nullptr));
    EVP_CIPHER_CTX_set_padding(m_aes.get(), 0);
}

Bytes WayKeys::Fold(const Bytes &b) {
    Bytes h = Sha256(b);
    for (int i = 0; i < 16; i++)
        h[i] ^= h[16 + i];
    h.resize(16);
    return h;
}

void WayKeys::StartPlus(uint64_t n, uint8_t *to) const {
    const uint64_t start = Little64(m_start.data()), low = start + n;
    const uint64_t high = Little64(m_start.data() + 8) + (low < start ? 1 : 0);
    std::memcpy(to, &low, 8);
    std::memcpy(to + 8, &high, 8);
}

Bytes WayKeys::CheckKeyOf(uint64_t n) const {
    if (n == 0)
        return m_first;
    Bytes b = m_first;
    b.resize(32);
    StartPlus(n * 44'910, b.data() + 16);
    return Fold(b);
}

void WayKeys::Xor(uint64_t position, uint8_t *b, size_t length) {
    if (length == 0)
        return;
    const uint64_t block = position / 16;
    const size_t skip = position % 16, n = (skip + length + 15) / 16;
    if (m_blocks.size() < n * 16) {
        m_blocks.resize(n * 16);
        m_stream.resize(n * 16);
    }
    for (size_t i = 0; i < n; i++)
        StartPlus(block + i, m_blocks.data() + i * 16);
    int out = 0;
    Need(EVP_EncryptUpdate(m_aes.get(), m_stream.data(), &out, m_blocks.data(), static_cast<int>(n * 16)));
    for (size_t i = 0; i < length; i++)
        b[i] ^= m_stream[skip + i];
}

// AES-GCM used for its tag only, with a starting vector of 16 bytes.
uint32_t WayKeys::Check(uint64_t position, const uint8_t *m, size_t length) {
    const uint64_t n = Stretch(position);
    size_t at = 0;
    while (at < m_checkers.size() && m_checkers[at].stretch != n)
        at++;
    if (at == m_checkers.size()) {
        Cipher c(EVP_CIPHER_CTX_new());
        Need(EVP_EncryptInit_ex(c.get(), EVP_aes_128_gcm(), nullptr, nullptr, nullptr));
        Need(EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_GCM_SET_IVLEN, 16, nullptr));
        Need(EVP_EncryptInit_ex(c.get(), nullptr, nullptr, CheckKeyOf(n).data(), nullptr));
        if (m_checkers.size() == 2)
            m_checkers.erase(m_checkers.begin());
        m_checkers.push_back({n, std::move(c)});
        at = m_checkers.size() - 1;
    } else if (at == 0 && m_checkers.size() == 2) {
        std::swap(m_checkers[0], m_checkers[1]);   // the one used last stands last
        at = 1;
    }
    EVP_CIPHER_CTX *c = m_checkers[at].gcm.get();
    uint8_t start[16], tag[16], none[16];
    StartPlus(position / 16, start);
    int out = 0;
    Need(EVP_EncryptInit_ex(c, nullptr, nullptr, nullptr, start));
    if (length)
        Need(EVP_EncryptUpdate(c, nullptr, &out, m, static_cast<int>(length)));
    Need(EVP_EncryptFinal_ex(c, none, &out));
    Need(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, tag));
    return Get32(tag);
}
