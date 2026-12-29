//
// As much of HTTP as the console speaks.
#pragma once

#include "net.h"

#include <map>

namespace Http {

struct Head {
    int code = 0;
    std::map<std::string, std::string> fields;   // names in small letters: the console's spelling varies

    std::string Get(const std::string &name) const;   // empty where it is not there
    uint32_t Reason() const;                          // why the console refused, its own code; 0 where it did not say
};

using Fields = std::vector<std::pair<std::string, std::string>>;
Bytes Request(const std::string &first, const Fields &fields);

// Reads not a byte past the empty line.
Head ReadHead(Tcp &c, int64_t waitMs);
// As long as the head says, or until the console closes.
Bytes ReadBody(const Head &h, Tcp &c, int64_t waitMs);

// What the console's own code for a refusal means to the person. PROTOCOL.md, 4.
Trouble Refusal(const Head &h, const Trouble &otherwise);

} // namespace Http

std::string Trim(const std::string &s);
std::string Lower(std::string s);
