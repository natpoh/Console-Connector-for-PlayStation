// The wake message is after ps4-remote-play, Copyright (c) 2018 Pierre Bourdon, Apache License
// 2.0, the search message after ps4-waker, Copyright (c) 2018 Daniel Leong, MIT License; both
// rewritten and changed. licenses/THIRD-PARTY.txt.
#include "discovery.h"

#include "http.h"

#include <iphlpapi.h>

#include <algorithm>
#include <cstdlib>
#include <set>
#include <sstream>

#pragma comment(lib, "iphlpapi.lib")

namespace Discovery {

const Door kPs4Door = {987, "00020020"};
const Door kPs5Door = {9302, "00030010"};

static std::string VersionLine(const Door &d) { return std::string("device-discovery-protocol-version:") + d.version + "\n"; }

static Bytes Closed(const std::string &s) {
    Bytes b = ToBytes(s);
    b.push_back(0);
    return b;
}

Bytes Search(const Door &d) { return Closed("SRCH * HTTP/1.1\n" + VersionLine(d)); }

Bytes Wake(const Bytes &registKey, const Door &d) {
    const std::string credential = std::to_string(std::strtoull(ToText(registKey).c_str(), nullptr, 16));
    return Closed("WAKEUP * HTTP/1.1\nclient-type:vr\nauth-type:R\nmodel:w\napp-type:r\nuser-credential:" + credential + "\n" +
                  VersionLine(d));
}

std::string Answer::Get(const std::string &name) const {
    const auto it = fields.find(name);
    return it == fields.end() ? "" : it->second;
}

std::string Answer::Id() const { return Lower(Get("host-id")); }

std::optional<Answer> Parse(const Bytes &m) {
    std::istringstream lines(ToText(m));
    std::string line;
    Answer a;
    if (!std::getline(lines, line) || line.rfind("HTTP/", 0) != 0 || line.find(' ') == std::string::npos ||
        (a.code = std::atoi(line.c_str() + line.find(' '))) == 0)
        return std::nullopt;
    while (std::getline(lines, line)) {
        const size_t colon = line.find(':');
        if (colon != std::string::npos && colon > 0)
            a.fields[Lower(Trim(line.substr(0, colon)))] = Trim(line.substr(colon + 1).c_str());
    }
    if (a.Id().empty())
        return std::nullopt;
    return a;
}

std::vector<Network> Networks() {
    std::vector<Network> l;
#ifdef BRIDGE_THIS_PC_ONLY
    // A build for tests, which must not reach a console at home.
    l.push_back({in4addr_loopback, in4addr_loopback});
#else
    ULONG size = 1 << 15;
    std::vector<uint8_t> room;
    ULONG r = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && r == ERROR_BUFFER_OVERFLOW; i++) {
        room.resize(size);
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                 reinterpret_cast<IP_ADAPTER_ADDRESSES *>(room.data()), &size);
    }
    if (r != NO_ERROR)
        return l;
    for (auto *a = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(room.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
            const in_addr own = reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr)->sin_addr;
            const uint32_t address = ntohl(own.s_addr);
            const uint32_t length = u->OnLinkPrefixLength;
            if (address >> 24 == 127 || address >> 16 == 0xa9fe || length == 0 || length > 30)
                continue;
            in_addr everybody;
            everybody.s_addr = htonl(address | (0xffffffffu >> length));
            l.push_back({own, everybody});
        }
    }
#endif
    return l;
}

void Ask(const std::vector<Network> &networks, const std::string &host, int64_t forMs, const Flag &stop,
         const std::function<bool(const Answer &)> &heard) {
    struct Way {
        Udp socket;
        in_addr to;
    };
    std::vector<Way> ways;
    if (!host.empty())
        ways.push_back({Udp(), AddressOf(host, 0).sin_addr});
    for (const Network &n : networks)
        try {
            ways.push_back({Udp(n.own), n.everybody});
        } catch (const Broken &) {
            // (one way out being closed is no reason not to try the others)
        }
    for (Way &w : ways)
        w.socket.Broadcast();

    std::set<std::string> known;
    const int64_t start = NowNs();
    int asked = 0;
    while (!stop) {
        const int64_t gone = (NowNs() - start) / kMs;
        if (gone >= forMs)
            return;
        if (gone >= forMs * asked / 3) {
            asked++;
            for (Way &w : ways)
                for (const Door &d : {kPs4Door, kPs5Door}) {
                    sockaddr_in to = {};
                    to.sin_family = AF_INET;
                    to.sin_port = htons(static_cast<u_short>(d.port));
                    to.sin_addr = w.to;
                    w.socket.SendTo(to, Search(d));
                }
        }
        fd_set ready;
        FD_ZERO(&ready);
        for (Way &w : ways)
            if (ready.fd_count < FD_SETSIZE)
                FD_SET(w.socket.s, &ready);
        if (ready.fd_count == 0)
            return;
        const timeval t = {0, 20'000};
        if (select(0, &ready, nullptr, nullptr, &t) <= 0)
            continue;
        for (Way &w : ways) {
            if (!FD_ISSET(w.socket.s, &ready))
                continue;
            Bytes m(2048);
            sockaddr_in from = {};
            int n = -1;
            try {
                n = w.socket.Receive(m.data(), m.size(), 0, &from);
            } catch (const Broken &) {
            }
            if (n < 0)
                continue;
            m.resize(n);
            std::optional<Answer> a = Parse(m);
            if (!a || !known.insert(a->Id()).second)
                continue;
            a->host = TextOf(from.sin_addr);
            if (heard(*a))
                return;
        }
    }
}

std::optional<Answer> AskOne(const std::string &host, int64_t forMs, const Flag &stop) {
    std::optional<Answer> found;
    Ask({}, host, forMs, stop, [&](const Answer &a) {
        found = a;
        return true;
    });
    return found;
}

void SendWake(const std::string &host, const Bytes &registKey, bool ps5) {
    const Door &d = ps5 ? kPs5Door : kPs4Door;
    Udp().SendTo(AddressOf(host, d.port), Wake(registKey, d));
}

} // namespace Discovery
