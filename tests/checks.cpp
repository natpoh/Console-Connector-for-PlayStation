//
// Everything that can be checked without a console: `bridge-checks <check-values.json>`.
// With a word more it does other things: see live.cpp, pads.cpp and watch.cpp.
#include "json.h"

#include "discovery.h"
#include "log.h"
#include "pad_in.h"
#include "ps_pad.h"
#include "repair.h"
#include "store.h"
#include "stream.h"

#include <objbase.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

int Live(int count, char **words);
int Watch(const char *name, const char *file);
int Pads(int seconds);

namespace {

Json values;

template <class A, class B> void Same(const A &is, const B &should) {
    if (!(is == should)) {
        std::ostringstream s;
        s << "is " << is << ", should be " << should;
        throw std::runtime_error(s.str());
    }
}
void Same(const Bytes &is, const Bytes &should) { Same(Hex(is), Hex(should)); }
void Same(const Bytes &is, const Json &should) { Same(Hex(is), should.text); }
void True(bool b, const char *what = "is not so") { if (!b) throw std::runtime_error(what); }
void Refuses(const std::function<void()> &f) {
    try {
        f();
    } catch (const std::exception &) {
        return;
    }
    throw std::runtime_error("was taken");
}
Bytes B(const std::string &hex) { return Unhex(hex).value(); }
Bytes B(const Json &j) { return B(j.text); }
Bytes Copies(size_t n, uint8_t v) { return Bytes(n, v); }
Bytes Counting(int from, int n) {
    Bytes b;
    for (int i = 0; i < n; i++)
        Add8(b, from + i);
    return b;
}

struct Name {
    const Dialect *d;
    const char *keys;
};
const Name kNew[] = {{&kPs4, "ps4"}, {&kPs5, "ps5"}};

// Slowly, and another way than the bridge does it.
uint8_t Product(int a, int b) {
    int r = 0;
    for (int n = 0; n < 8; n++)
        if (b >> n & 1)
            r ^= a << n;
    for (int n = 14; n >= 8; n--)
        if (r >> n & 1)
            r ^= 0x11d << (n - 8);
    return static_cast<uint8_t>(r);
}

std::string Events(const PadState &a, const PadState &b) {
    std::string s;
    for (const Bytes &e : PadOut::Events(a, b))
        s += (s.empty() ? "" : " ") + Hex(e);
    return s;
}
PadState Buttons(uint32_t bits, int l2 = 0, int r2 = 0) {
    PadState p;
    p.buttons = bits;
    p.l2 = l2;
    p.r2 = r2;
    return p;
}

// A pad that is not there, for PadIn.
struct FakePads {
    static inline std::atomic<int> slot{-1}, buttons{0}, shaken{-1};
    static DWORD WINAPI Get(DWORD i, XINPUT_STATE *s) {
        if (static_cast<int>(i) != slot)
            return ERROR_DEVICE_NOT_CONNECTED;
        *s = {};
        s->Gamepad.wButtons = static_cast<WORD>(buttons.load());
        return ERROR_SUCCESS;
    }
    static DWORD WINAPI Set(DWORD, XINPUT_VIBRATION *v) {
        shaken = v->wLeftMotorSpeed / 257 << 8 | v->wRightMotorSpeed / 257;
        return ERROR_SUCCESS;
    }
};

// A report as a pad sends it, written down by where each thing stands in the whole of it.
struct Made {
    PsKind kind;
    bool bluetooth;
    const char *name;
    size_t size;
    Bytes head;
    size_t sticks, l2, r2, buttons, turning, acceleration, touches;   // the last three 0: it has none

    Bytes Still() const {
        Bytes b(size);
        std::copy(head.begin(), head.end(), b.begin());
        std::fill_n(b.begin() + sticks, 4, static_cast<uint8_t>(0x80));
        b[buttons] = 8;
        if (touches) {
            b[touches] = b[touches + 4] = 0x80;
            b[acceleration + 3] = 0x20;   // 8192 upwards
        }
        return b;
    }
};
const Made kMade[] = {
    {PsKind::kDualShock4, false, "DualShock 4, USB", 64, {0x01}, 1, 8, 9, 5, 13, 19, 35},
    {PsKind::kDualShock4, true, "DualShock 4, Bluetooth", 547, {0x11, 0xc0, 0x00}, 3, 10, 11, 7, 15, 21, 37},
    {PsKind::kDualShock4, true, "DualShock 4, Bluetooth, short", 547, {0x01}, 1, 8, 9, 5, 0, 0, 0},
    {PsKind::kDualSense, false, "DualSense, USB", 64, {0x01}, 1, 5, 6, 8, 16, 22, 33},
    {PsKind::kDualSense, true, "DualSense, Bluetooth", 78, {0x31, 0x00}, 2, 6, 7, 9, 17, 23, 34},
    {PsKind::kDualSense, true, "DualSense, Bluetooth, short", 78, {0x01}, 1, 8, 9, 5, 0, 0, 0},
};
uint32_t Bit(PadState::Button b) { return 1u << b; }
void Low16(Bytes &b, size_t at, int v) {
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void Near(float is, float should, float by = 0.002f) {
    if (!(std::fabs(is - should) <= by))
        Same(is, should);
}

// Sony pads that are not there, for PadIn.
struct FakeHid {
    static inline std::mutex lock;
    static inline std::map<std::string, Bytes> there, shaken;   // by a name; what each sends, and was sent
    static inline bool held = false;
    struct Device : HidDevice {
        explicit Device(std::string n) : name(std::move(n)) {}
        int Read(uint8_t *to, size_t) override {
            std::lock_guard<std::mutex> hold(lock);
            const auto p = there.find(name);
            if (p == there.end())
                return -1;
            if ((odd = !odd) || p->second.empty())
                return 0;
            std::copy(p->second.begin(), p->second.end(), to);
            return static_cast<int>(p->second.size());
        }
        bool Write(const Bytes &b) override {
            std::lock_guard<std::mutex> hold(lock);
            shaken[name] = b;
            return true;
        }
        Bytes Feature(uint8_t) override { return {}; }
        const std::string name;
        bool odd = false;
    };
    static PadIn::Source Source() {
        return {FakePads::Get, FakePads::Set, [] {
            std::lock_guard<std::mutex> hold(lock);
            std::vector<HidFound> l;
            for (const auto &[name, report] : there)
                l.push_back({std::wstring(name.begin(), name.end()), 0x054c, static_cast<uint16_t>(name[0] == 'd' ? 0x09cc : 0x0ce6), false});
            return l;
        }, [](const HidFound &f, bool *h) -> std::unique_ptr<HidDevice> {
            std::lock_guard<std::mutex> hold(lock);
            if ((*h = held))
                return nullptr;
            std::string name;
            for (const wchar_t c : f.path)
                name += static_cast<char>(c);
            return std::make_unique<Device>(name);
        }};
    }
    static void Send(const std::string &name, const Bytes &b) {
        std::lock_guard<std::mutex> hold(lock);
        there[name] = b;
    }
    static void Pull(const std::string &name) {
        std::lock_guard<std::mutex> hold(lock);
        there.erase(name);
    }
};

// What PadIn tells, and waiting for it.
struct Heard {
    std::mutex lock;
    PadState last;
    std::vector<uint32_t> pressed;   // every change of the buttons
    std::string said, notes;
    PadIn::Sink Sink() {
        return {[this](const PadState &p) {
                    std::lock_guard<std::mutex> hold(lock);
                    if (p.buttons != last.buttons)
                        pressed.push_back(p.buttons);
                    last = p;
                },
                [this](const char *name) { std::lock_guard<std::mutex> hold(lock); said += name ? std::string(name) + ", " : "none, "; },
                [this](const std::string &s) { std::lock_guard<std::mutex> hold(lock); notes += s; }};
    }
    void Becomes(const char *what, const std::function<bool()> &f) {
        for (int i = 0; i < 400; i++, Sleep(5)) {
            std::lock_guard<std::mutex> hold(lock);
            if (f())
                return;
        }
        throw std::runtime_error(std::string("it did not come about: ") + what + "; said: " + said);
    }
};

const std::vector<std::pair<const char *, std::function<void()>>> tests = {
    {"search is what the consoles answer to", [] {
        Same(ToText(Discovery::Search(Discovery::kPs4Door)), std::string("SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00020020\n\0", 60));
        Same(ToText(Discovery::Search(Discovery::kPs5Door)), std::string("SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n\0", 60));
    }},
    {"wake says what a client known to work's says", [] {
        Same(ToText(Discovery::Wake(ToBytes("01234567"), Discovery::kPs4Door)),
             std::string("WAKEUP * HTTP/1.1\nclient-type:vr\nauth-type:R\nmodel:w\napp-type:r\nuser-credential:19088743\n"
                         "device-discovery-protocol-version:00020020\n") + '\0');
        True(ToText(Discovery::Wake(ToBytes("ffffffff"), Discovery::kPs4Door)).find("user-credential:4294967295\n") != std::string::npos);
    }},
    {"a console's answer", [] {
        const auto a = Discovery::Parse(ToBytes("HTTP/1.1 620 Server Standby\nhost-id:AABBCCDDEEFF\nhost-type:PS4\nhost-name:My: PS4\n"
                                                "host-request-port:997\nsystem-version:14050001\nrunning-app-name:A Game\n"));
        True(a && a->Resting() && !a->On());
        Same(a->Id() + a->Type() + a->Name() + a->System() + a->Get("running-app-name"), std::string("aabbccddeeffPS4My: PS414050001A Game"));
        True(Discovery::Parse(ToBytes("HTTP/1.1 200 Ok\r\nhost-id:1\r\n"))->On());
        for (const char *s : {"", "\n", "SRCH * HTTP/1.1\n", "HTTP/1.1\n", "HTTP/1.1 ok\nhost-id:1\n", "HTTP/1.1 200 Ok\n"})
            True(!Discovery::Parse(ToBytes(s)), s);
    }},
    {"a search asks again until it is answered, and hears a console once", [] {
        Udp console(in4addr_loopback);
        sockaddr_in at = {};
        int size = sizeof(at);
        const int bound = 9302;   // (the PS5's door; the stand-in may hold the PS4's)
        sockaddr_in door = AddressOf("127.0.0.1", bound);
        Udp ps5(in4addr_loopback);
        Socket raw(SOCK_DGRAM, IPPROTO_UDP);
        if (bind(raw.s, reinterpret_cast<const sockaddr *>(&door), sizeof(door)) != 0)
            return std::printf("      (skipped: a stand-in runs)\n"), void();
        getsockname(raw.s, reinterpret_cast<sockaddr *>(&at), &size);
        std::thread t([&] {
            int asked = 0;
            for (int64_t end = NowNs() + 2 * kSecond; NowNs() < end; Sleep(5)) {
                char m[512];
                sockaddr_in who = {};
                int n = sizeof(who);
                const int got = recvfrom(raw.s, m, sizeof(m), 0, reinterpret_cast<sockaddr *>(&who), &n);
                if (got <= 0 || ++asked < 2)   // the first is lost
                    continue;
                const std::string a = "HTTP/1.1 200 Ok\nhost-id:42\nhost-type:PS5\n";
                for (int i = 0; i < 2; i++)
                    sendto(raw.s, a.data(), static_cast<int>(a.size()), 0, reinterpret_cast<const sockaddr *>(&who), n);
            }
        });
        int heard = 0;
        Discovery::Ask({}, "127.0.0.1", 1200, kNever, [&](const Discovery::Answer &a) {
            heard += a.Id() == "42" && a.host == "127.0.0.1" && a.Ps5();
            return false;
        });
        t.join();
        Same(heard, 1);
    }},
    {"which way a console speaks", [] {
        const auto of = [](const char *system) { return std::string(Dialect::Of(false, system).version); };
        Same(of("14050001") + of("09600001") + of("08000001") + of("07550001") + of("05550001") + of("") + of("x"),
             std::string("10.010.010.09.08.010.010.0"));
        Same(std::string(Dialect::Of(true, "10200000").version), std::string("1.0"));
    }},
    {"the old pairing is what Pierre Bourdon's was", [] {
        // From an earlier program of ours, whose constants came from ps4-remote-play itself.
        const auto r = Pairing::Ask(kPs4System7, 12345678, Counting(1, 8), Copies(480, 'A'), Counting(0, 16));
        Same(Hex(&r.body[0x11c], 16), std::string("363b4bed0a6adf522bd9caaf47e517d3"));
        Same(Hex(&r.body[480], 50), std::string("4f4fee5a6927ef763fc43c166883cd97560a8806d4d200764d71519fb2cedc8cbc778107b1866a8787c081e358a0a25c7e85"));
    }},
    {"pairing, by the check values", [] {
        for (const auto &[d, keys] : kNew) {
            const Json &v = values["pairing"][keys];
            const uint64_t account = std::stoull(v["account"].text, nullptr, 16);
            Bytes number(8);
            std::memcpy(number.data(), &account, 8);
            const auto r = Pairing::Ask(*d, std::stoul(v["number_on_screen"].text), number, B(v["filler"]), B(v["salt"]));
            Same(r.cipher.key, v["key"]);
            Same(r.body, v["body"]);
            Same(ToText(r.cipher.Decrypt(0, B(v["answer_body"]))), v["answer_text"].text);
            const Paired p = Pairing::ReadAnswer(ToBytes(v["answer_text"].text), "h", d->Type());
            Same(p.id + p.name + p.type + ToText(p.registKey), std::string("020000000001Test console") + d->Type() + "1a2b3c4d");
            Same(p.rpKey.size(), 16u);
        }
    }},
    {"a pairing answer that lacks something", [] {
        for (const char *t : {"PS4-Mac: AABB\r\n",
                              "PS4-Mac: AABBCCDDEEFF\r\nPS4-RegistKey: 0000\r\nRP-Key: 000102030405060708090a0b0c0d0e0f\r\n",
                              "PS4-Mac: AABBCCDDEEFF\r\nPS4-RegistKey: 303\r\nRP-Key: 000102030405060708090a0b0c0d0e0f\r\n",
                              "PS4-Mac: AABBCCDDEEFF\r\nPS4-RegistKey: 30\r\nRP-Key: 00\r\n", "\x01\x80\xff:"})
            Refuses([&] { Pairing::ReadAnswer(ToBytes(t), "h", "PS4"); });
    }},
    {"a session, by the check values", [] {
        for (const auto &[d, keys] : kNew) {
            const Json &v = values["session"][keys];
            const PortCipher c = PortCipher::ForSession(*d, B(v["nonce"]), B(v["rp_key"]));
            Same(c.key, v["key"]);
            Same(c.salt, v["salt"]);
            Control control("10.0.0.1", c, *d, {}, kNever);
            const Bytes device = B(v["device_id"]);
            const std::string sent = ToText(control.Opening(ToBytes("1a2b3c4d"), Bytes(device.begin() + 10, device.begin() + 26)));
            for (const std::string name : {"RP-Auth", "RP-Did", "RP-OSType", "RP-StartBitrate", "RP-StreamingType"}) {
                if (name == "RP-StreamingType" && !d->ps5)
                    continue;
                const std::string should = v[name == "RP-StreamingType" ? "RP-StreamingType_h264" : name].text;
                True(sent.find("\r\n" + name + ": " + should + "\r\n") != std::string::npos, name.c_str());
            }
            Bytes text = ToBytes(v["launch_text_example"].text);
            const std::string without = Base64(c.HideLaunch(text));
            text.push_back(0);
            True(Base64(c.HideLaunch(text)) == v["launch_text_hidden"].text || without == v["launch_text_hidden"].text, "launch text");
        }
    }},
    {"a launch text is JSON", [] {
        for (const auto &[d, keys] : kNew) {
            Link link;
            link.toUs = 1400;
            link.rttUs = 2500;
            const Json m = Json::Read(Stream::LaunchText(*d, Wish(), link, Bytes(16)));
            Same(m["network"]["rtt"].text + m["network"]["mtu"].text + m["network"]["bwKbpsSent"].text, std::string("3140010000"));
            Same(m["handshakeKey"].text, std::string("AAAAAAAAAAAAAAAAAAAAAA=="));
            Same(m.map.count("videoCodec"), d->ps5 ? 1u : 0u);
            Same(m["streamResolutions"][0]["resolution"]["width"].text, std::string("1280"));
        }
    }},
    {"the stream's keys, by the check values", [] {
        const Json &v = values["stream_keys"];
        const KeyPair ours(B(v["client_private"])), theirs(B(v["console_private"]));
        Same(ours.Public(), v["client_public"]);
        Same(theirs.Public(), v["console_public"]);
        Same(ours.With(theirs.Public()), v["Z"]);
        Same(theirs.With(ours.Public()), v["Z"]);
        Same(Hmac(B(v["H"]), {ours.Public()}), v["client_signature"]);
        for (const auto &[name, direction] : {std::pair("to_console", 2), std::pair("to_client", 3)}) {
            const Json &w = v[name];
            WayKeys k(B(v["Z"]), B(v["H"]), direction);
            Same(k.Key(), w["K"]);
            Same(k.Start(), w["V"]);
            for (const auto &[at, should] : w["key_stream_32_bytes_at"].map) {
                Bytes b(32);
                k.Xor(std::stoull(at), b.data(), 32);
                Same(b, should);
            }
            for (const auto &[at, should] : w["check_key_at"].map)
                Same(k.CheckKey(std::stoull(at)), should);
        }
    }},
    {"a public key that is none is refused", [] {
        const KeyPair k;
        Bytes off = k.Public();
        off[64]++;
        Refuses([&] { k.With(off); });
        Refuses([&] { k.With(Bytes(65)); });
        Refuses([&] { k.With({4}); });
        for (int i = 0; i < 5; i++) {
            const KeyPair o;
            Same(k.With(o.Public()), o.With(k.Public()));
        }
    }},
    {"datagrams, by the check values", [] {
        const Json &keys = values["stream_keys"];
        WayKeys send(B(keys["Z"]), B(keys["H"]), 2), receive(B(keys["Z"]), B(keys["H"]), 3);
        for (const auto &[name, d] : values["datagrams"].map) {
            Bytes m = B(d["datagram"]);
            const uint64_t position = std::stoull(d["position"].text);
            const int kind = m[0] & 15;
            const size_t checkAt = kind == 0 ? 5 : kind == 5 ? 7 : kind == 1 || kind == 6 ? 8 : 10;
            const size_t positionAt = kind == 0 ? 9 : kind == 5 ? 11 : kind == 1 || kind == 6 ? 4 : 14;
            const uint32_t check = Get32(&m[checkAt]);
            Same(Get32(&m[positionAt]), static_cast<uint32_t>(position));
            Set32(&m[checkAt], 0);
            if (kind == 0 || kind == 5)
                Set32(&m[positionAt], 0);
            WayKeys &k = name.find("client") != std::string::npos ? receive : send;
            True(k.Check(position, m.data(), m.size()) == check, name.c_str());
            const size_t at = kind == 1 || kind == 6 ? 12 : kind == 2 ? 21 : kind == 3 ? 19 : 0;
            if (at == 0)
                continue;
            k.Turn(position, &m[at], m.size() - at);
            Same(Hex(&m[at], m.size() - at), d.map.count("content") ? d["content"].text : values["pad"]["state_content_at_rest"].text);
        }
    }},
    {"a check value is right again after a change of its key, and back", [] {
        const Bytes shared = RandomBytes(32), own = RandomBytes(16), m = RandomBytes(100);
        WayKeys k(shared, own, 2);
        for (const uint64_t p : {0ull, 45'016ull, 44'992ull, 90'016ull, 44'992ull, 135'008ull, 0ull})
            Same(k.Check(p, m.data(), m.size()), WayKeys(shared, own, 2).Check(p, m.data(), m.size()));
    }},
    {"a position gets its upper half back", [] {
        Positions p;
        for (const uint64_t v : {0ull, 100ull, 0x7fffffffull, 0xfffffff0ull, 0x100000010ull, 0xffffffe0ull, 0x100000020ull,
                                 0x170000000ull, 0x1e0000000ull, 0x200000000ull}) {
            Same(p.Of(static_cast<uint32_t>(v)), v);
            p.Accepted(v);
        }
    }},
    {"loss repair, by the check values", [] {
        for (const Json &c : values["repair"].list) {
            const int k = std::stoi(c["k"].text), m = std::stoi(c["m"].text);
            for (int i = 0; i < m; i++)
                for (int j = 0; j < k; j++)
                    Same(static_cast<int>(Repair::Share(i, j, m)), std::stoi(c["c"][i][j].text));
            std::vector<Bytes> all;
            for (const char *part : {"own_units", "repair_units"})
                for (const Json &u : c[part].list)
                    all.push_back(B(u));
            // every way to lose as many as can be lost, and one more
            for (uint32_t gone = 0; gone < 1u << (k + m); gone++) {
                const int n = std::popcount(gone);
                if (n > m + 1 || (n == m + 1 && !(gone & ((1u << k) - 1))))
                    continue;
                std::vector<Bytes> u = all;
                for (int i = 0; i < k + m; i++)
                    if (gone >> i & 1)
                        u[i].clear();
                Same(Repair::Mend(u, k), n <= m);
                for (int j = 0; j < k && n <= m; j++)
                    Same(u[j], all[j]);
            }
        }
    }},
    {"pictures come whole and in order, whatever happens to their units", [] {
        std::vector<Bytes> sent, got;
        std::string bad;
        Pictures p({[&](Bytes data, int size) { Same(size, 3); got.push_back(std::move(data)); },
                    [&](uint32_t first, uint32_t last) { bad += std::to_string(first) + "-" + std::to_string(last) + " "; }});
        std::mt19937 r(7);
        const auto to = [&](int n) { return static_cast<int>(r() % n); };
        int64_t now = 0;
        std::vector<Bytes> late;
        for (int n = 0; n < 300; n++) {
            std::vector<Bytes> own;
            Bytes whole;
            size_t most = 0;
            const int parts = 1 + to(9), m = n >= 100 && n <= 104 ? 0 : 2;
            for (int i = 0; i < parts; i++) {
                own.push_back(RandomBytes(i == 0 ? 60 : 1 + to(60)));
                AddAll(whole, own.back());
                most = std::max(most, own.back().size());
            }
            for (Bytes &u : own) {
                const uint8_t shorter = static_cast<uint8_t>(most - u.size());
                u.insert(u.begin(), {0, shorter});
            }
            std::vector<Bytes> units = own;
            for (int i = 0; i < m; i++) {
                Bytes sum(most + 2);
                for (int j = 0; j < parts; j++)
                    for (size_t x = 0; x < own[j].size(); x++)
                        sum[x] ^= Product(Repair::Share(i, j, m), own[j][x]);
                units.push_back(sum);
            }
            std::vector<Bytes> out;
            for (size_t i = 0; i < units.size(); i++) {
                Bytes d(21);
                d[0] = 2;
                Set16(&d[3], 65400 + n);   // (over the end of 16 bits)
                Set32(&d[5], static_cast<uint32_t>(i << 21 | (units.size() - 1) << 10 | m));
                d[20] = 3 << 5;
                AddAll(d, units[i]);
                out.push_back(d);
            }
            std::shuffle(out.begin(), out.end(), r);
            const bool lost = (n >= 50 && n <= 52) || n == 102 || n == 200;
            if (lost) {
                out.erase(out.begin(), n == 51 || n == 102 ? out.end() : out.begin() + m + 1);
            } else {
                sent.push_back(whole);
                out.erase(out.begin(), out.begin() + to(m + 1));
            }
            // the last unit of some comes among those of the next
            std::vector<Bytes> mine = late;
            late.clear();
            if (n % 5 == 0 && !lost) {
                late.push_back(out.back());
                out.pop_back();
            }
            mine.insert(mine.end(), out.begin(), out.end());
            for (const Bytes &u : mine)
                p.Unit(u.data(), 21, u.size() - 21, now);
            now += 16 * kMs;
            p.Flow(now);
        }
        for (const Bytes &u : late)
            p.Unit(u.data(), 21, u.size() - 21, now);
        True(got == sent, "the pictures differ");
        Same(bad, std::string("65450-65451 65452-65452 65502-65502 64-64 "));
        True(p.Mended() > 100, "none was mended");
    }},
    {"sound packets are taken from the copies when lost", [] {
        std::string got, should;
        Sounds s([&](const Bytes &b) { got += (b.size() == 1 ? "-" : std::to_string(Get32(b.data()))) + " "; });
        // 5 and 6 are lost, 10 and 11 change places, 20 to 23 are lost: two of them for good
        for (const int n : {1, 2, 3, 4, 7, 8, 9, 11, 10, 12, 13, 14, 15, 16, 17, 18, 19, 24, 25}) {
            Bytes d(19);
            d[0] = 3;
            Set16(&d[3], n);
            d[7] = 8;
            d[8] = 0x21;
            for (const int k : {n, n - 2, n - 1}) {
                Add32(d, k);
                Add32(d, 0);
            }
            s.Units(d.data(), 19, 24);
        }
        for (int n = 1; n <= 25; n++)
            should += (n == 20 || n == 21 ? "-" : std::to_string(n)) + " ";
        Same(got, should);
    }},
    {"the pad's state, by the check values", [] {
        const Json &v = values["pad"], &w = v["state_content_moving"];
        Same(PadOut::State(false, PadState()), v["state_content_at_rest"]);
        PadState p;
        p.lx = std::stoi(w["sticks"][0].text);
        p.ly = std::stoi(w["sticks"][1].text);
        p.rx = std::stoi(w["sticks"][2].text);
        p.ry = std::stoi(w["sticks"][3].text);
        Motion &m = p.motion;
        for (int i = 0; i < 3; i++) {
            m.turning[i] = std::stof(w["turning"][i].text);
            m.acceleration[i] = std::stof(w["acceleration"][i].text);
        }
        for (int i = 0; i < 4; i++)
            m.orientation[i] = std::stof(w["orientation_xyzw"][i].text);
        Same(PadOut::State(false, p), w["content"]);
        Same(PadOut::State(true, PadState()).size(), 28u);
    }},
    {"what is pressed and let go", [] {
        Same(Events(PadState(), Buttons(1 << 4)), std::string("8088ff"));
        Same(Events(Buttons(1 << 4), Buttons(1 << 12, 200, 3)), std::string("808800 80ac 8086c8 808703"));
        Same(Events(Buttons(0xffff), PadState()),
             std::string("808000 808100 808200 808300 808800 808900 808a00 808b00 808400 808500 808f 8090 808c 808d 808e 8091"));
        Same(Events(PadState(), Buttons(0xffff)),
             std::string("8080ff 8081ff 8082ff 8083ff 8088ff 8089ff 808aff 808bff 8084ff 8085ff 80af 80b0 80ac 80ad 80ae 80b1"));
        Same(Events(Buttons(3, 1, 2), Buttons(3, 1, 2)), std::string());
    }},
    {"pad events are said again, the newest first", [] {
        std::vector<std::string> said;
        int states = 0;
        PadOut p(false, [&](bool state, uint32_t sequence, size_t items, const Bytes &content) {
            if (state)
                states++;
            else
                said.push_back(std::to_string(sequence) + " " + std::to_string(items) + " " + Hex(content));
        });
        p.Set(Buttons(1 << 4), 0);
        p.Set(PadState(), 1 * kMs);
        Same(said.at(0) + "|" + said.at(1), std::string("0 1 8088ff|1 2 8088008088ff"));
        for (int ms = 2; ms <= 1000; ms++)
            p.Tick(ms * kMs);
        Same(said.size(), 6u);
        True(std::all_of(said.begin() + 1, said.end(), [&](const std::string &s) { return s == said[1]; }));
        Same(states, 6);   // the first, and one every 200 ms
        for (int i = 1; i <= 40; i++)
            p.Set(Buttons(0, i), 2 * kSecond + i);
        Same(said.back().substr(0, 6), std::string("41 16 "));
    }},
    {"messages of the console's own format", [] {
        const Bytes b = Fields().Put(1, 300).Put(2, "ab").Put(3, Fields().Put(1, true).Put(1, 7)).Put(20, Bytes(200)).Out();
        Same(Hex(b).substr(0, 32), std::string("08ac02120261621a0408010807a201c8"));
        const ReadFields f(b);
        True(f.Number(1) == 300 && f.Text(2) == "ab" && f.Inner(3)->Number(1) == 7 && f.Find(20)->size() == 200 && f.Number(9) == -1);
        for (size_t n = 1; n < b.size(); n++)
            if (n != 3 && n != 7 && n != 13)
                Refuses([&] { ReadFields(Bytes(b.begin(), b.begin() + n)); });
        Refuses([] { ReadFields(Copies(20, 0xff)); });
    }},
    {"which pictures stand on their own", [] {
        True(IsKeyPicture(B("00000001091000000001065500000001658880")));
        True(!IsKeyPicture(B("000000010910000001419a00000165")));
        True(!IsKeyPicture(Bytes(3)));
    }},
    {"base64 and hex", [] {
        for (int n = 0; n < 20; n++) {
            const Bytes b = RandomBytes(n);
            Same(Unbase64(Base64(b)).value(), b);
            Same(Unhex(Hex(b)).value(), b);
        }
        True(!Unbase64("abc") && !Unbase64("a*c=") && !Unhex("abc") && !Unhex("zz"));
    }},
    {"the console's own words for a refusal", [] {
        Http::Head h;
        h.fields["rp-application-reason"] = "80108b10";
        Same(Http::Refusal(h, Trouble("")).what(), std::string("Another device is using Remote Play on the console"));
        h.fields["rp-application-reason"] = "80100000";
        Same(Http::Refusal(h, Trouble("other")).what(), std::string("other"));
    }},

    {"the pairing file", [] {
        const auto all = Store::Read("\xef\xbb\xbf# a remark\r\nstray=1\n[console]\nname=My = PS4\nid=02AABBCCDDEE\nhost=192.0.2.5\ntype=PS4\n"
                                     "regist_key=30313233343536370000000000000000\nrp_key=000102030405060708090a0b0c0d0e0f\nanother=8\nodd line\n"
                                     "\n[console]\nname=no keys\nid=1\n[console]\nname=short\nregist_key=3031\nrp_key=0001\n"
                                     "[console]\nname=\xd0\x9f\xd0\xa1" "5\ntype=PS5\nregist_key=3031\nrp_key=000102030405060708090a0b0c0d0e0f\n");
        Same(all.size(), 2u);
        Same(all[0].name + all[0].id + all[0].host + all[0].type + ToText(all[0].registKey), std::string("My = PS402aabbccddee192.0.2.5PS401234567"));
        Same(all[1].name, std::string("\xd0\x9f\xd0\xa1" "5"));
        const std::string text = Store::Write(all);
        True(text.find("regist_key=30313233343536370000000000000000\nrp_key=000102030405060708090a0b0c0d0e0f\n") != std::string::npos);
        Same(Store::Write(Store::Read(text)), text);
    }},
    {"a pairing takes the place of the old one", [] {
        wchar_t folder[MAX_PATH];
        GetTempPathW(MAX_PATH, folder);
        const std::wstring path = std::wstring(folder) + L"\x43f\x430\x440\x438 " + std::to_wstring(GetCurrentProcessId()) + L".txt";
        Paired p{"aa", "one", "PS4", "h1", ToBytes("01234567"), Counting(0, 16)};
        Store s(path);
        Same(s.All().size(), 0u);
        Refuses([&] { s.Find(""); });
        s.Keep(p);
        p.id = "bb";
        s.Keep(p);          // the same name, another console
        p.id = "aa";
        p.name = "renamed";
        s.Keep(p);
        p.id = "";
        p.host = "h2";
        s.Keep(p);          // no id: by its name
        const Store again(path);
        Same(again.All().size(), 2u);
        Same(again.Find("").name + again.Find("").host + again.Find("one").id, std::string("renamedh2bb"));
        Refuses([&] { s.Forget("nobody"); });
        s.Forget("renamed");
        Same(Store(path).All().size(), 1u);
        True(GetFileAttributesW((path + L".new").c_str()) == INVALID_FILE_ATTRIBUTES);
        DeleteFileW(path.c_str());
    }},
    {"an entry we cannot read is not lost", [] {
        const std::string old = "[console]\nname=old\nid=cc\nother_key=1234\nkind=7\n";
        std::vector<Store::Foreign> foreign;
        auto all = Store::Read("[console]\nname=one\nid=aa\ntype=PS4\nregist_key=3031\nrp_key=000102030405060708090a0b0c0d0e0f\n" + old, &foreign);
        Same(all.size(), 1u);
        const std::string text = Store::Write(all, foreign);
        True(text.find(old) != std::string::npos);
        wchar_t folder[MAX_PATH];
        GetTempPathW(MAX_PATH, folder);
        const std::wstring path = std::wstring(folder) + L"foreign " + std::to_wstring(GetCurrentProcessId()) + L".txt";
        const auto now = [&] { std::ifstream f(path, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); };
        std::ofstream(path, std::ios::binary) << text;
        Paired p{"dd", "new", "PS5", "h", ToBytes("01234567"), Counting(0, 16)};
        Store s(path);
        s.Keep(p);
        True(now().find(old) != std::string::npos, "lost at a new pairing");
        s.Forget("one");
        True(now().find(old) != std::string::npos, "lost at forgetting another");
        p.id = "cc";
        s.Keep(p);
        True(now().find("other_key") == std::string::npos, "a new pairing of the same console takes its place");
        DeleteFileW(path.c_str());
    }},
    {"an XInput pad as the console's", [] {
        PadMap m;
        const auto of = [&](int buttons, SHORT ly = 0) {
            XINPUT_GAMEPAD g = {};
            g.wButtons = static_cast<WORD>(buttons);
            g.sThumbLY = ly;
            return m.Of(g);
        };
        const auto bit = [](PadState::Button b) { return 1u << b; };
        Same(of(XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_Y).buttons, bit(PadState::kCross) | bit(PadState::kTriangle));
        Same(of(XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_LEFT_THUMB).buttons,
             bit(PadState::kCircle) | bit(PadState::kSquare) | bit(PadState::kL3));
        Same(of(0, -32768).ly, 32767);
        Same(of(0, 32767).ly, -32767);
        const int back = XINPUT_GAMEPAD_BACK, start = XINPUT_GAMEPAD_START;
        Same(of(back).buttons, bit(PadState::kTouchpad));
        Same(of(back | start).buttons, bit(PadState::kPs));
        Same(of(start).buttons, 0u);   // still from the two together
        Same(of(0).buttons, 0u);
        Same(of(start).buttons, bit(PadState::kOptions));
    }},
    {"a pad that comes, shakes and is pulled out", [] {
        Heard h;
        FakePads::slot = 2;
        FakePads::buttons = XINPUT_GAMEPAD_A;
        {
            PadIn in(h.Sink(), FakeHid::Source());
            h.Becomes("cross", [&] { return h.last.buttons == Bit(PadState::kCross); });
            in.Rumble(200, 90);
            h.Becomes("shaking", [&] { return FakePads::shaken == (200 << 8 | 90); });
            FakePads::slot = -1;
            h.Becomes("gone", [&] { return h.last == PadState() && h.said == "Xbox gamepad, none, "; });
            FakePads::slot = 0;
            h.Becomes("back", [&] { return h.said == "Xbox gamepad, none, Xbox gamepad, " && FakePads::shaken == (200 << 8 | 90); });
        }
        Same(FakePads::shaken.load(), 0);   // it stands still when all is over
        FakePads::slot = -1;
    }},
    {"the names of devices", [] {
        HidFound f;
        True(Hid::OfPath(L"\\\\?\\HID#VID_054C&PID_09CC&MI_03#a&1b&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}", &f));
        True(f.vendor == 0x054c && f.product == 0x09cc && !f.bluetooth);
        True(Hid::OfPath(L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002054c_pid&0ce6#a&1&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}", &f));
        True(f.vendor == 0x054c && f.product == 0x0ce6 && f.bluetooth);
        for (const wchar_t *s : {L"", L"\\\\?\\HID#VID_", L"\\\\?\\HID#ConvertedDevice&Col01#5&0&0000#{4d1e55b2}", L"\\\\?\\hid#vid_054c", L"\\\\?\\hid#vid_4c&pid_9"})
            True(!Hid::OfPath(s, &f));
        True(PsKindOf(0x054c, 0x05c4) == PsKind::kDualShock4 && PsKindOf(0x054c, 0x09cc) == PsKind::kDualShock4);
        True(PsKindOf(0x054c, 0x0ce6) == PsKind::kDualSense && PsKindOf(0x054c, 0x0df2) == PsKind::kDualSense);
        for (const int product : {0x0ba0, 0x0cde, 0x0e45, 0x0e46, 0x0268})   // the USB receiver, PS VR2, its controllers, DualShock 3
            True(PsKindOf(0x054c, static_cast<uint16_t>(product)) == PsKind::kNone);
        True(PsKindOf(0x045e, 0x09cc) == PsKind::kNone);
        for (const HidFound &there : Hid::List())   // (this PC's own, if any: only looked at)
            True(there.vendor == 0x054c);
    }},
    {"reading and writing a device as Windows does it", [] {
        // A pipe in the device's place: the same calls, one report at a time.
        const std::wstring name = L"\\\\.\\pipe\\bridge-checks-" + std::to_wstring(GetCurrentProcessId());
        const HANDLE pad = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, 1, 4096, 4096, 0, nullptr);
        const HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        True(pad != INVALID_HANDLE_VALUE && h != INVALID_HANDLE_VALUE, "no pipe");
        DWORD mode = PIPE_READMODE_MESSAGE, n = 0;
        SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
        auto d = Hid::Over(h, 64, 40, 64);
        uint8_t b[1024];
        Same(d->Read(b, sizeof(b)), 0);
        Same(d->Read(b, sizeof(b)), 0);
        for (int i = 1; i <= 5; i++)
            WriteFile(pad, Copies(64, static_cast<uint8_t>(i)).data(), 64, &n, nullptr);
        for (int i = 1; i <= 5; i++) {   // all that waits, in order, without waiting
            Same(d->Read(b, sizeof(b)), 64);
            True(b[0] == i && b[63] == i);
        }
        Same(d->Read(b, sizeof(b)), 0);
        for (int i = 1; i <= 2; i++) {
            True(d->Write(Copies(32, static_cast<uint8_t>(i))));
            True(ReadFile(pad, b, sizeof(b), &n, nullptr) && n == 40);   // as long as its longest
            Same(Bytes(b, b + n), B(Hex(Copies(32, static_cast<uint8_t>(i))) + "0000000000000000"));
        }
        True(d->Feature(5).empty());
        const int64_t start = NowNs();
        CloseHandle(pad);
        Sleep(1);
        Same(d->Read(b, sizeof(b)), -1);
        d.reset();
        // Closed while a report is still waited for.
        const HANDLE idle = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE, 1, 4096, 4096, 0, nullptr);
        d = Hid::Over(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr), 64, 40, 64);
        Same(d->Read(b, sizeof(b)), 0);
        d.reset();
        CloseHandle(idle);
        True(NowNs() - start < kSecond, "closing it takes long");
    }},
    {"PlayStation pads: every button, stick and trigger", [] {
        for (const Made &m : kMade)
            try {
                PsPad pad(m.kind, m.bluetooth, PsMeasure());
                const auto of = [&](const std::function<void(Bytes &)> &change) {
                    Bytes b = m.Still();
                    change(b);
                    True(pad.Take(b.data(), b.size(), kSecond), "not taken");
                    return pad.Now();
                };
                True(of([](Bytes &) {}) == PadState(), "at rest it is not still");
                const PadState::Button buttons[3][8] = {
                    {{}, {}, {}, {}, PadState::kSquare, PadState::kCross, PadState::kCircle, PadState::kTriangle},
                    {PadState::kL1, PadState::kR1, {}, {}, PadState::kShare, PadState::kOptions, PadState::kL3, PadState::kR3},
                    {PadState::kPs, PadState::kTouchpad, {}, {}, {}, {}, {}, {}}};
                for (int i = 0; i < 24; i++) {
                    if (i < 4)
                        continue;
                    const PadState p = of([&](Bytes &b) { b[m.buttons + i / 8] |= 1 << i % 8; });
                    // (in the third byte the rest is a counter, or the DualSense's own buttons)
                    const bool none = i == 10 || i == 11 || i > 17;
                    Same(p.buttons, none ? 0u : Bit(buttons[i / 8][i % 8]));
                    True(p.l2 == (i == 10 ? 255 : 0) && p.r2 == (i == 11 ? 255 : 0), "a trigger that is only a button");
                }
                const uint32_t up = Bit(PadState::kUp), right = Bit(PadState::kRight), down = Bit(PadState::kDown), left = Bit(PadState::kLeft);
                const uint32_t hat[] = {up, up | right, right, right | down, down, down | left, left, left | up, 0, 0};
                for (int i = 0; i < 10; i++)
                    Same(of([&](Bytes &b) { b[m.buttons] = static_cast<uint8_t>(i); }).buttons, hat[i]);
                for (int i = 0; i < 4; i++)
                    for (const auto &[raw, should] : {std::pair(0, -32768), {255, 32767}, {128, 0}, {64, -16384}}) {
                        const PadState p = of([&](Bytes &b) { b[m.sticks + i] = static_cast<uint8_t>(raw); });
                        const int is[] = {p.lx, p.ly, p.rx, p.ry};   // (y grows downwards on both sides)
                        for (int n = 0; n < 4; n++)
                            Same(is[n], n == i ? should : 0);
                    }
                for (const int v : {0, 1, 130, 255}) {
                    const PadState p = of([&](Bytes &b) { b[m.l2] = static_cast<uint8_t>(v); b[m.r2] = static_cast<uint8_t>(255 - v); });
                    True(p.l2 == v && p.r2 == 255 - v);
                }
                Same(pad.SendsAll(), m.touches > 0);
                // What is no report of its state, or is cut short, changes nothing.
                const PadState before = of([&](Bytes &b) { b[m.buttons] = 0x28; });
                Bytes other = m.Still();
                other[0] = 0x21;
                True(!pad.Take(other.data(), other.size(), kSecond) && !pad.Take(other.data(), 0, kSecond));
                const Bytes cut = m.Still();
                for (size_t n = 1; n < 10; n++)
                    True(!pad.Take(cut.data(), n, kSecond), "a report cut short");
                True(pad.Now() == before);
            } catch (const std::exception &e) {
                throw std::runtime_error(std::string(m.name) + ": " + e.what());
            }
    }},
    {"fingers on the touchpad", [] {
        // A known example: finger 5 at 960, 471.
        PadState five;
        five.fingers[0] = {5, 960, 471};
        const std::string example = values["datagrams"]["pad_events_to_console"]["touch_example"].text;
        Same(Events(PadState(), five), example.substr(example.rfind(' ') + 1));
        for (const Made &m : kMade) {
            if (!m.touches)
                continue;
            PsPad pad(m.kind, m.bluetooth, PsMeasure());
            PadState last;
            const auto touch = [&](int id0, int x0, int y0, int id1 = 0x80, int x1 = 0, int y1 = 0, bool click = false) {
                Bytes b = m.Still();
                for (const auto &[at, id, x, y] : {std::tuple(m.touches, id0, x0, y0), {m.touches + 4, id1, x1, y1}}) {
                    b[at] = static_cast<uint8_t>(id);
                    b[at + 1] = static_cast<uint8_t>(x);
                    b[at + 2] = static_cast<uint8_t>(x >> 8 | y << 4);
                    b[at + 3] = static_cast<uint8_t>(y >> 4);
                }
                b[m.buttons + 2] = click ? 2 : 0;
                True(pad.Take(b.data(), b.size(), kSecond));
                const std::string s = Events(last, pad.Now());
                last = pad.Now();
                return s;
            };
            const bool ds4 = m.kind == PsKind::kDualShock4;
            const int rows = ds4 ? 942 : 1080;
            Same(touch(0x07, 0, 0), std::string("d000000000"));
            Same(touch(0x07, 1919, rows - 1), std::string("d00077f3ad"));              // the far corner: 1919, 941
            Same(touch(0x07, 1919, rows - 1), std::string());
            Same(touch(0x07, 960, rows / 2, 0x08, 16, 0), std::string("d0003c01d7 d001010000"));   // 960, 471; a second finger
            Same(touch(0x87, 960, rows / 2, 0x08, 16, 0, true), std::string("c0003c01d7 80b1"));   // the finger's end, then the click
            Same(touch(0x09, 960, rows / 2, 0x88, 16, 0), std::string("8091 d0023c01d7 c001010000"));   // the click's end first
            Same(touch(0x0a, 960, rows / 2), std::string("c0023c01d7 d0033c01d7"));    // lifted and put down between two reports
            Same(touch(0, 0, 0), std::string("c0033c01d7"));                          // all 0 is no finger
            Same(touch(0x0b, 4095, 4095), std::string("d00477f3ad"));                  // never off its edge
        }
        // Moving fingers are told no more often than the sticks; where they come to rest is told.
        std::vector<Bytes> said;
        PadOut out(false, [&](bool state, uint32_t, size_t, const Bytes &content) { if (!state) said.push_back(content); });
        PadState p;
        p.fingers[0].number = 0;
        for (int ms = 0; ms <= 100; ms += 4) {
            p.fingers[0].x = std::min(ms, 90);
            out.Set(p, kSecond + ms * kMs);
        }
        Same(said.size(), 13u);
        Same(Hex(Bytes(said.back().begin(), said.back().begin() + 5)), std::string("d00005a000"));
        const size_t before = said.size();
        p.fingers[0].x = 50;
        out.Set(p, kSecond + 101 * kMs);
        p.fingers[0].number = -1;
        out.Set(p, kSecond + 102 * kMs);   // its end is never late
        True(said.size() >= before + 1 && said.back()[0] == 0xc0);
    }},
    {"how a pad is held and turned", [] {
        for (const Made &m : kMade) {
            if (!m.touches)
                continue;
            // As its own measuring says: middles 10, 20, 30; 540 degrees a second is 9000 one way and 8000 the other from there.
            Bytes f(64);
            const bool apart = m.kind == PsKind::kDualShock4 && m.bluetooth;
            for (int i = 0; i < 3; i++) {
                Low16(f, 1 + 2 * i, 10 + 10 * i);
                Low16(f, apart ? 7 + 2 * i : 7 + 4 * i, 10 + 10 * i + 9000);
                Low16(f, apart ? 13 + 2 * i : 9 + 4 * i, 10 + 10 * i - 8000);
                Low16(f, 23 + 4 * i, 8200 + 100 * i);   // 1 g and -1 g
                Low16(f, 25 + 4 * i, -8000 + 100 * i);
            }
            Low16(f, 19, 540);
            Low16(f, 21, 540);
            PsPad pad(m.kind, m.bluetooth, PsMeasure(m.kind, m.bluetooth, f));
            const auto of = [&](std::array<int, 3> turning, std::array<int, 3> acceleration, int64_t ns) {
                Bytes b = m.Still();
                for (int i = 0; i < 3; i++) {
                    Low16(b, m.turning + 2 * i, turning[i]);
                    Low16(b, m.acceleration + 2 * i, acceleration[i]);
                }
                pad.Take(b.data(), b.size(), ns);
                return pad.Now().motion;
            };
            const std::array<int, 3> still = {10, 20, 30}, flat = {100, 200 + 8100, 300};
            Motion is = of(still, flat, kSecond);
            for (int i = 0; i < 3; i++) {
                Near(is.turning[i], 0);
                Near(is.acceleration[i], i == 1 ? 1.0f : 0.0f);
                Near(is.orientation[i], 0);
            }
            Near(is.orientation[3], 1);
            // A quarter of a turn a second to the left, for one second.
            const int quarter = 17000 * 90 / 1080;
            for (int ms = 4; ms <= 1000; ms += 4)
                is = of({10, 20 + quarter, 30}, flat, kSecond + ms * kMs);
            Near(is.turning[1], 1.5708f);
            Near(is.orientation[1], 0.7071f, 0.01f);
            Near(is.orientation[3], 0.7071f, 0.01f);
            // Stood on its lower edge: up is along its z. It finds that by itself.
            for (int ms = 1004; ms <= 9000; ms += 4)
                is = of(still, {100, 200, 300 + 8100}, kSecond + ms * kMs);
            const float *q = is.orientation;
            Near(2 * (q[1] * q[2] - q[0] * q[3]), 1, 0.01f);
            Near(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3], 1);
            // The other way round it does so at once, when it lies that way from the start.
            PsPad other(m.kind, m.bluetooth, PsMeasure());
            Bytes b = m.Still();
            Low16(b, m.acceleration + 2, 0);
            Low16(b, m.acceleration + 4, 8192);
            other.Take(b.data(), b.size(), kSecond);
            Near(other.Now().motion.orientation[0], -0.7071f);
            Near(other.Now().motion.orientation[3], 0.7071f);
        }
        // Measures that make no sense are not taken: 90 degrees a second are 1440 then.
        for (const Bytes &f : {Bytes(), Bytes(20), Bytes(64), Bytes(64, 0xff), Counting(0, 64)}) {
            const PsMeasure m(PsKind::kDualShock4, false, f);
            Near(1440 * m.turning[0].one, 1.5708f);
            Near(8192 * m.acceleration[2].one, 1);
            Near(m.turning[1].middle + m.acceleration[1].middle, 0);
        }
    }},
    {"shaking a PlayStation pad", [] {
        const auto of = [](PsKind k, bool bluetooth) { return Hex(PsPad::Shake(k, bluetooth, 0xc8, 0x5a)); };
        const auto zeros = [](size_t n) { return std::string(2 * n, '0'); };
        Same(of(PsKind::kDualShock4, false), "050100005ac8" + zeros(26));
        Same(of(PsKind::kDualSense, false), "0203002d64" + zeros(43));
        // (the last four: zlib.crc32 of a2 and all before them)
        Same(of(PsKind::kDualShock4, true), "11c4000100005ac8" + zeros(66) + "8c5bcceb");
        Same(of(PsKind::kDualSense, true), "31001003002d64" + zeros(67) + "a7c846b8");
    }},
    {"PlayStation pads that come and go", [] {
        const Made &usb = kMade[0], &sense = kMade[3];
        const auto press = [](const Made &m, int byte, int bits) {
            Bytes b = m.Still();
            b[m.buttons + byte] |= static_cast<uint8_t>(bits);
            return b;
        };
        Heard h;
        FakePads::slot = -1;
        FakeHid::Send("ds4", press(usb, 0, 0x20));   // there from the start, with cross pressed
        {
            PadIn in(h.Sink(), FakeHid::Source());
            h.Becomes("cross", [&] { return h.last.buttons == Bit(PadState::kCross) && h.said == "DualShock 4, "; });
            in.Rumble(200, 90);
            h.Becomes("shaking", [&] { std::lock_guard<std::mutex> hold(FakeHid::lock); return FakeHid::shaken["ds4"] == PsPad::Shake(PsKind::kDualShock4, false, 200, 90); });
            // Pulled out with all of it held.
            Bytes all = press(usb, 1, 0xff);
            all[usb.buttons] = 0xf1;
            all[usb.buttons + 2] = 3;
            all[usb.sticks] = 255;
            all[usb.l2] = 200;
            all[usb.touches] = 1;
            FakeHid::Send("ds4", all);
            h.Becomes("all of it", [&] { return std::popcount(h.last.buttons) == 14 && h.last.lx == 32767 && h.last.l2 == 200 && h.last.fingers[0].number == 0; });
            FakeHid::Pull("ds4");
            h.Becomes("let go", [&] { return h.last == PadState() && h.said == "DualShock 4, none, "; });
            // Back; and it falls silent.
            FakeHid::Send("ds4", all);
            h.Becomes("back", [&] { return h.last.l2 == 200 && h.said == "DualShock 4, none, DualShock 4, "; });
            FakeHid::Send("ds4", {});
            h.Becomes("silent", [&] { return h.last == PadState(); });
            FakeHid::Send("ds4", usb.Still());
            // Another one is plugged in, and plays from then on; until the first is touched again.
            FakeHid::Send("sense", sense.Still());
            h.Becomes("the new one", [&] { return h.said == "DualShock 4, none, DualShock 4, DualSense, "; });
            FakeHid::Send("ds4", press(usb, 0, 0x40));
            h.Becomes("the first", [&] { return h.last.buttons == Bit(PadState::kCircle) && h.said.ends_with("DualSense, DualShock 4, "); });
            FakeHid::Send("ds4", usb.Still());
            h.Becomes("nothing pressed", [&] { return h.last.buttons == 0; });
            FakeHid::Pull("ds4");
            h.Becomes("the other", [&] { return h.said.ends_with("DualShock 4, DualSense, "); });
            h.Becomes("it shakes", [&] { std::lock_guard<std::mutex> hold(FakeHid::lock); return FakeHid::shaken["sense"] == PsPad::Shake(PsKind::kDualSense, false, 200, 90); });
        }
        Same(FakeHid::shaken["sense"], PsPad::Shake(PsKind::kDualSense, false, 0, 0));
        // Kept by another program: said once, and tried again.
        Heard k;
        FakeHid::held = true;
        {
            PadIn in(k.Sink(), FakeHid::Source());
            k.Becomes("the note", [&] { return k.notes == "a DualSense is there, but another program keeps it for itself"; });
            Sleep(1200);
            FakeHid::held = false;
            k.Becomes("ours", [&] { return k.said == "DualSense, "; });
            True(std::count(k.notes.begin(), k.notes.end(), ',') == 1);
        }
        FakeHid::Pull("sense");
    }},
    {"a PlayStation pad and an Xbox one", [] {
        const Made &usb = kMade[0];
        const auto share = [&](bool pressed) {
            Bytes b = usb.Still();
            b[usb.buttons + 1] = pressed ? 0x10 : 0;
            return b;
        };
        Heard h;
        FakePads::buttons = 0;
        FakePads::slot = 1;
        PadIn in(h.Sink(), FakeHid::Source());
        h.Becomes("the Xbox one", [&] { return h.said == "Xbox gamepad, "; });
        FakeHid::Send("ds4", usb.Still());
        h.Becomes("the DualShock 4", [&] { return h.said == "Xbox gamepad, DualShock 4, "; });
        // The same pad twice, as Steam shows it: the Xbox one is ahead, and a little late to let go.
        // Never may its Back come through, which would be the touchpad's click.
        for (int i = 0; i < 5; i++) {
            FakePads::buttons = XINPUT_GAMEPAD_BACK;
            Sleep(30);
            FakeHid::Send("ds4", share(true));
            Sleep(150);
            FakeHid::Send("ds4", share(false));
            Sleep(30);
            FakePads::buttons = 0;
            Sleep(120);
        }
        {
            std::lock_guard<std::mutex> hold(h.lock);
            Same(h.pressed.size(), 10u);
            True(std::all_of(h.pressed.begin(), h.pressed.end(), [](uint32_t b) { return b == 0 || b == Bit(PadState::kShare); }));
            Same(h.said, std::string("Xbox gamepad, DualShock 4, "));
        }
        // One that is really another: it takes over while the first lies untouched, and gives it back.
        FakePads::buttons = XINPUT_GAMEPAD_A;
        h.Becomes("the Xbox one again", [&] { return h.last.buttons == Bit(PadState::kCross) && h.said.ends_with("DualShock 4, Xbox gamepad, "); });
        FakePads::buttons = 0;
        FakeHid::Send("ds4", share(true));
        h.Becomes("the DualShock 4 again", [&] { return h.last.buttons == Bit(PadState::kShare) && h.said.ends_with("Xbox gamepad, DualShock 4, "); });
        FakeHid::Pull("ds4");
        h.Becomes("what is left", [&] { return h.last.buttons == 0 && h.said.ends_with("DualShock 4, Xbox gamepad, "); });
        FakePads::slot = -1;
    }},
};

} // namespace

int main(int count, char **words) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || count < 2)
        return 2;
    const std::string what = words[1];
    if (what == "pads")
        return Pads(count > 2 ? std::atoi(words[2]) : 60);
    if (what == "crash") {
        LogCrashes();
        SetErrorMode(SEM_NOGPFAULTERRORBOX);   // (no window and no report of Windows')
        if (count > 2)
            std::thread([] { throw std::runtime_error("as asked"); }).join();
        RaiseException(0xc0000005, 0, 0, nullptr);
    }
    if (what == "live")
        return Live(count - 2, words + 2);
    if (what == "watch" && count == 4)
        return Watch(words[2], words[3]);
    std::ifstream f(what, std::ios::binary);
    std::stringstream text;
    text << f.rdbuf();
    values = Json::Read(text.str());
    size_t good = 0;
    for (const auto &[name, test] : tests)
        try {
            test();
            good++;
            std::printf("ok    %s\n", name);
        } catch (const std::exception &e) {
            std::printf("FAIL  %s: %s\n", name, e.what());
        }
    std::printf("%zu of %zu\n", good, tests.size());
    return good == tests.size() ? 0 : 1;
}
