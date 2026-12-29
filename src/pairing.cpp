// The pairing request of the older PS4 systems is after ps4-remote-play, Copyright (c) 2018
// Pierre Bourdon, Apache License 2.0; rewritten and changed. licenses/THIRD-PARTY.txt.
#include "pairing.h"

#include <windows.h>

#include <sstream>

namespace Pairing {

namespace {

constexpr int64_t kWaitMs = 10'000;

// Which Remote Play this is, to the consoles that do not take plain "Windows".
std::string Client() {
    const std::vector<Bytes> &rows = FixedKeys::Table("client.name");
    return Hex(rows.at(0)) + Hex(rows.at(1));
}

// Answered only while the number is on the screen.
bool Waiting(const std::string &host, bool ps5) {
    const char mark = ps5 ? '3' : '2';
    const uint8_t question[] = {'S', 'R', 'C', static_cast<uint8_t>(mark), 0};
    Udp s;
    s.Connect(host, kPort);
    for (int i = 0; i < 6; i++) {
        uint8_t m[64];
        try {
            s.Send(question, sizeof(question));
            const int n = s.Receive(m, sizeof(m), 500);
            if (n >= 4 && std::string(m, m + 4) == std::string("RES") + mark)
                return true;
        } catch (const Refused &) {
            return false;
        }
    }
    return false;
}

} // namespace

Request Ask(const Dialect &d, uint32_t pin, const Bytes &account, const Bytes &filler, const Bytes &salt) {
    if (filler.size() != kFiller || salt.size() != 16 || account.size() != 8)
        throw std::invalid_argument("pairing request");
    const std::string names = d.keys;
    Bytes b = filler, key;
    uint8_t number[4];
    Set32(number, pin);
    if (d.old) {
        key = FixedKeys::One("ps4_old.pairing_key");
        for (int i = 0; i < 4; i++)
            key[i] ^= number[i];
        const Bytes &mask = FixedKeys::One("ps4_old.mask_b");
        for (int i = 0; i < 16; i++)
            b[0x11c + i] = static_cast<uint8_t>((salt[i] - i - 0x29) ^ mask[i]);
    } else {
        key = FixedKeys::Table(names + ".pairing_key")[b[0x18d] & 0x1f];
        for (int i = 0; i < 4; i++)
            key[12 + i] ^= number[i];
        const Bytes &mask = FixedKeys::Table(names + ".pairing_mask")[b[0] >> 3];
        for (int i = 0; i < 16; i++) {
            const uint8_t hidden = static_cast<uint8_t>((salt[i] ^ mask[i]) + i + (d.ps5 ? 0xd3 : 0x29));
            b[i < 8 ? 0x191 + i : 0x0c7 + i - 8] = hidden;
        }
    }
    PortCipher cipher(d, key, salt);
    const std::string text = "Client-Type: " + (d.old ? std::string("Windows") : Client()) + "\r\nNp-AccountId: " + Base64(account) + "\r\n";
    AddAll(b, cipher.Encrypt(0, ToBytes(text)));
    return {b, cipher};
}

Paired ReadAnswer(const Bytes &text, const std::string &host, const std::string &type) {
    std::map<std::string, std::string> f;
    std::istringstream lines(ToText(text));
    std::string line;
    while (std::getline(lines, line)) {
        const size_t colon = line.find(':');
        if (colon != std::string::npos && colon > 0)
            f[Trim(line.substr(0, colon))] = Trim(line.substr(colon + 1));
    }
    const auto bytes = [&](const std::string &name, size_t least, size_t most) {
        const std::optional<Bytes> b = Unhex(f[name]);
        if (!b || b->size() < least || b->size() > most)
            throw Trouble("The console's answer is not one we can read", "Report this");
        return *b;
    };
    Paired p;
    p.registKey = bytes(type + "-RegistKey", 1, 16);
    while (!p.registKey.empty() && p.registKey.back() == 0)
        p.registKey.pop_back();
    if (p.registKey.empty())
        throw Trouble("The console's answer is not one we can read", "Report this");
    p.rpKey = bytes("RP-Key", 16, 16);
    p.id = Hex(bytes(type + "-Mac", 6, 6));
    p.name = f[type + "-Nickname"].empty() ? type : f[type + "-Nickname"];
    p.type = type;
    p.host = host;
    return p;
}

Paired Pair(const std::string &host, uint32_t pin, const Bytes &account, const Dialect &d) {
    if (&d == &kPs4System5)
        throw Trouble("The console's system is too old for this", "Update its system software");
    const Trouble notWaiting("The console is not waiting to be paired",
                             d.ps5 ? "Open System > Remote Play > Link Device on it and leave the page with the number open"
                                   : "Open Remote Play Connection Settings > Add Device on it and leave the page with the number open");
    if (!Waiting(host, d.ps5))
        throw notWaiting;
    Sleep(100);   // (it does not take a connection at once)
    const Request r = Ask(d, pin, account);
    try {
        Tcp c(host, kPort, kWaitMs, kNever);
        // The second line looks like an old mistake of Sony's; whether it is needed is not known.
        Bytes m = Http::Request(std::string("POST ") + d.pairPath + " HTTP/1.1\r\n HTTP/1.1",
                                {{"HOST", c.LocalAddress()},
                                 {"User-Agent", "remoteplay Windows"},   // (the console takes only those it knows)
                                 {"Connection", "close"},
                                 {"Content-Length", std::to_string(r.body.size())},
                                 {"RP-Version", d.version}});
        AddAll(m, r.body);
        c.Send(m);
        const Http::Head h = Http::ReadHead(c, kWaitMs);
        if (h.code != 200)
            throw Http::Refusal(h, Trouble("The console did not take the number",
                                           "It changes every few minutes, and the account has to be the one used on the console"));
        return ReadAnswer(r.cipher.Decrypt(0, Http::ReadBody(h, c, kWaitMs)), host, d.Type());
    } catch (const Refused &) {
        throw notWaiting;
    } catch (const Broken &) {
        throw Trouble("The console broke off while pairing", "Try again with a new number");
    }
}

} // namespace Pairing
