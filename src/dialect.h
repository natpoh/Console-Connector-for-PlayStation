//
// The ways the consoles speak, and the fixed keys each of them has.
// PROTOCOL.md, 0 and "The fixed keys".
#pragma once

#include "bytes.h"

// From the one file that holds them (fixed_keys.txt, a resource of the exe).
namespace FixedKeys {
const std::vector<Bytes> &Table(const std::string &name);
const Bytes &One(const std::string &name);
}

struct Dialect {
    const char *version;   // what goes over the line as RP-Version: the console's protocol, not its system
    bool ps5, old;
    const char *keys;      // the names of its rows in the fixed keys
    const char *pairPath, *sessionPath, *controlPath;

    int Stream() const { return ps5 ? 12 : 9; }   // what the stream calls itself
    const char *Type() const { return ps5 ? "PS5" : "PS4"; }

    // `system`: "14050001" for 14.05; a PS4 that does not say is taken for a new one.
    static const Dialect &Of(bool ps5, const std::string &system);
    static const Dialect *OfVersion(const std::string &version);   // null: none of them
};

extern const Dialect kPs4System5, kPs4System7, kPs4, kPs5;
