//
// How a console answers "who is there", and how one is woken. PROTOCOL.md, 2 and 3.
#pragma once

#include "dialect.h"
#include "net.h"

#include <functional>
#include <map>

namespace Discovery {

// Where a kind of console listens, and the version it is spoken to in.
struct Door {
    int port;
    const char *version;
};
extern const Door kPs4Door, kPs5Door;

struct Answer {
    int code = 0;
    std::map<std::string, std::string> fields;
    std::string host;   // the address it came from

    std::string Get(const std::string &name) const;
    std::string Id() const;                                        // 12 hex digits, small letters
    std::string Name() const { return Get("host-name"); }
    std::string System() const { return Get("system-version"); }   // "14050001" for 14.05
    bool Ps5() const { return Get("host-type") == "PS5" || Get("device-discovery-protocol-version") == kPs5Door.version; }
    const char *Type() const { return Ps5() ? "PS5" : "PS4"; }
    bool On() const { return code == 200; }
    bool Resting() const { return code == 620; }
};

Bytes Search(const Door &door);
// `registKey`: the console's registration key, whose bytes spell a number in hex.
Bytes Wake(const Bytes &registKey, const Door &door);
std::optional<Answer> Parse(const Bytes &m);   // nothing: not a console's answer

// One of the PC's networks: our address on it, and the one that reaches everybody there.
struct Network {
    in_addr own, everybody;
};
std::vector<Network> Networks();

// Asks everybody on `networks`, and `host` where there is one, three times in `forMs`.
// `heard` gets each console once, and may end the search with true.
void Ask(const std::vector<Network> &networks, const std::string &host, int64_t forMs, const Flag &stop,
         const std::function<bool(const Answer &)> &heard);
std::optional<Answer> AskOne(const std::string &host, int64_t forMs, const Flag &stop);

void SendWake(const std::string &host, const Bytes &registKey, bool ps5);

} // namespace Discovery
