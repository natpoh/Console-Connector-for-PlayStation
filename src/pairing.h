//
// Pairing by the number on the console's screen. PROTOCOL.md, 4.
#pragma once

#include "http.h"
#include "port_cipher.h"

// A console we are paired with, and what it gave us for it. Never logged.
struct Paired {
    std::string id, name, type, host;
    Bytes registKey;   // without the zeros after it
    Bytes rpKey;       // 16 bytes
    bool Ps5() const { return type == "PS5"; }
};

namespace Pairing {

constexpr int kPort = 9295;
constexpr size_t kFiller = 0x1e0;

// The body of a request, and what its answer is read with.
struct Request {
    Bytes body;
    PortCipher cipher;
};
Request Ask(const Dialect &d, uint32_t pin, const Bytes &account, const Bytes &filler = RandomBytes(kFiller),
            const Bytes &salt = RandomBytes(16));
Paired ReadAnswer(const Bytes &text, const std::string &host, const std::string &type);

// `pin`: the eight digits; `account`: its number, lowest byte first. Asks once and never again by itself.
Paired Pair(const std::string &host, uint32_t pin, const Bytes &account, const Dialect &d);

} // namespace Pairing
