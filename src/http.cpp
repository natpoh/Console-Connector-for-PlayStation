#include "http.h"

#include <algorithm>
#include <cstdlib>

std::string Trim(const std::string &s) {
    const char *space = " \t\r\n";
    const size_t from = s.find_first_not_of(space);
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(space) - from + 1);
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    return s;
}

namespace Http {

constexpr size_t kLongest = 1 << 16;

std::string Head::Get(const std::string &name) const {
    const auto it = fields.find(Lower(name));
    return it == fields.end() ? "" : it->second;
}

uint32_t Head::Reason() const { return std::strtoul(Get("RP-Application-Reason").c_str(), nullptr, 16); }

Bytes Request(const std::string &first, const Fields &fields) {
    std::string s = first + "\r\n";
    for (const auto &[name, value] : fields)
        s += name + ": " + value + "\r\n";
    return ToBytes(s + "\r\n");
}

static std::string Line(Tcp &c, int64_t waitMs) {
    std::string s;
    for (;;) {
        uint8_t b = 0;
        if (c.Receive(&b, 1, waitMs) == 0)
            throw Broken("the answer broke off");
        if (b == '\n')
            break;
        if (s.size() > 8192)
            throw Broken("a line without an end");
        s += static_cast<char>(b);
    }
    while (!s.empty() && s.back() == '\r')
        s.pop_back();
    return s;
}

Head ReadHead(Tcp &c, int64_t waitMs) {
    Head h;
    const std::string first = Line(c, waitMs);
    const size_t space = first.find(' ');
    if (first.rfind("HTTP/", 0) != 0 || space == std::string::npos || (h.code = std::atoi(first.c_str() + space)) == 0)
        throw Broken("not an HTTP answer");
    for (;;) {
        const std::string l = Line(c, waitMs);
        if (l.empty())
            return h;
        if (h.fields.size() > 100)
            throw Broken("an answer without an end");
        const size_t colon = l.find(':');
        if (colon != std::string::npos && colon > 0)
            h.fields[Lower(Trim(l.substr(0, colon)))] = Trim(l.substr(colon + 1));
    }
}

Bytes ReadBody(const Head &h, Tcp &c, int64_t waitMs) {
    const std::string said = h.Get("Content-Length");
    const size_t length = said.empty() ? kLongest : std::strtoul(said.c_str(), nullptr, 10);
    if (length > kLongest)
        throw Broken("an answer that is too long");
    Bytes b(length);
    size_t n = 0;
    while (n < length) {
        const size_t got = c.Receive(b.data() + n, length - n, waitMs);
        if (got == 0) {
            if (!said.empty())
                throw Broken("the answer broke off");
            break;
        }
        n += got;
    }
    b.resize(n);
    return b;
}

Trouble Refusal(const Head &h, const Trouble &otherwise) {
    switch (h.Reason()) {
    case 0x80108b09: return Trouble("The console did not take the number", "It changes every few minutes: read it again");
    case 0x80108b02: return Trouble("The console belongs to another PSN account", "Sign in with the account that is used on it");
    case 0x80108b10: {
        // (also said for some seconds after a session was left)
        Trouble t("Another device is using Remote Play on the console", "Close it there first");
        t.passing = true;
        return t;
    }
    case 0x80108b11: return Trouble("The console speaks another version", "Update its system software");
    case 0x80108b15: return Trouble("Remote Play stopped working on the console", "Restart the console");
    default: return otherwise;
    }
}

} // namespace Http
