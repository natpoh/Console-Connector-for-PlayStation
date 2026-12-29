#include "control.h"

#include "log.h"

#include <algorithm>
#include <set>

// ── the leave ───────────────────────────────────────────────────────────────

Leave Leave::Ask(const Paired &p, const std::string &host, const Dialect &first, const Flag &stop) {
    // A console that has just woken says that it is on before it listens; and who woke it, we may not know.
    const int64_t patient = NowNs() + 15 * kSecond;
    const Dialect *d = &first;
    std::set<const Dialect *> tried;
    for (;;) {
        tried.insert(d);
        Http::Head h;
        try {
            Tcp c(host, Pairing::kPort, 5000, stop);
            c.Send(Http::Request(std::string("GET ") + d->sessionPath + " HTTP/1.1",
                                 {{"Host", host + ":" + std::to_string(Pairing::kPort)},
                                  {"User-Agent", "remoteplay Windows"},
                                  {"Connection", "close"},
                                  {"Content-Length", "0"},
                                  {"RP-Registkey", Hex(p.registKey)},
                                  {"Rp-Version", d->version}}));
            h = Http::ReadHead(c, 5000);
        } catch (const Broken &e) {
            if (NowNs() < patient && !stop) {
                Sleep(500);
                continue;
            }
            if (dynamic_cast<const Refused *>(&e))
                throw Trouble("Remote Play is switched off on the console",
                              d->ps5 ? "Turn it on in System > Remote Play" : "Turn it on in Remote Play Connection Settings");
            throw;
        }
        if (h.code == 200) {
            const std::optional<Bytes> nonce = Unbase64(h.Get("RP-Nonce"));
            if (!nonce || nonce->size() != 16)
                throw Trouble("The console's answer is not one we can read", "Report this");
            return {d, *nonce};
        }
        // It may only want another version. (5.0 is what some say who mean 9.0.)
        const std::string said = h.Get("RP-Version");
        const Dialect *wants = Dialect::OfVersion(said == "5.0" ? "9.0" : said);
        if ((h.Reason() != 0x80108b11 && h.Reason() != 0x80108bff) || !wants || tried.count(wants) || wants->ps5 != d->ps5)
            throw Http::Refusal(h, Trouble("The console did not open a session", "Pair with it again"));
        d = wants;
    }
}

// ── the connection ──────────────────────────────────────────────────────────

Bytes Control::Opening(const Bytes &registKey, const Bytes &own) {
    const auto hidden = [&](const Bytes &m) { return Base64(m_cipher.Encrypt(m_sent++, m)); };
    Bytes key = registKey, device = Unhex("00180000000700400080").value();
    key.resize(16);
    AddAll(device, own);
    device.resize(32);
    Http::Fields f = {{"Host", m_host + ":" + std::to_string(Pairing::kPort)}, {"User-Agent", "remoteplay Windows"},
                      {"Connection", "keep-alive"}, {"Content-Length", "0"}};
    f.emplace_back("RP-Auth", hidden(key));
    f.emplace_back("RP-Version", m_d.version);
    f.emplace_back("RP-Did", hidden(device));
    f.emplace_back("RP-ControllerType", "3");
    f.emplace_back("RP-ClientType", "11");
    f.emplace_back("RP-OSType", hidden(ToBytes(std::string_view("Win10.0.0\0", 10))));
    f.emplace_back("RP-ConPath", "1");
    if (m_d.ps5)
        f.emplace_back("RP-PadProcNo", "3");
    if (!m_d.old)
        f.emplace_back("RP-StartBitrate", hidden(Bytes(4)));
    if (m_d.ps5)
        f.emplace_back("RP-StreamingType", hidden({1, 0, 0, 0}));   // H.264
    return Http::Request(std::string("GET ") + m_d.controlPath + " HTTP/1.1", f);
}

void Control::Open(const Bytes &registKey) {
    const Bytes request = Opening(registKey, RandomBytes(16));
    const auto ask = [&] {
        m_line = std::make_unique<Tcp>(m_host, Pairing::kPort, 5000, m_stop);
        m_line->Send(request);
        return Http::ReadHead(*m_line, 5000);
    };
    Http::Head h;
    try {
        h = ask();
    } catch (const TimedOut &) {
        if (m_stop)
            throw;
        h = ask();
    }
    if (h.code != 200)
        throw Http::Refusal(h, Trouble("The console did not open a session", "Pair with it again"));
    const std::optional<Bytes> server = Unbase64(h.Get("RP-Server-Type"));
    if (server && server->size() == 16)
        m_server = m_cipher.Decrypt(m_heard++, *server)[0];
    if (h.Get("RP-Prohibit") == "1")
        m_sink.blocked(true);
    m_open = true;
    m_reader = std::thread([this] { Read(); });
}

void Control::Read() {
    try {
        for (;;)
            One();
    } catch (const std::exception &e) {
        // (by the console, or because all is over)
        m_gone = !m_stop && !m_closed;
        if (!m_closed)
            m_sink.gone(e.what());
    }
}

Bytes Control::Full(size_t n) {
    Bytes b(n);
    size_t at = 0;
    while (at < n) {
        const size_t got = m_line->Receive(b.data() + at, n - at, -1);
        if (got == 0)
            throw Broken("closed by the console");
        at += got;
    }
    return b;
}

void Control::One() {
    const Bytes head = Full(8);
    const uint32_t length = Get32(head.data());
    if (length > 1 << 16)
        throw Broken("a control message that is too long");
    const Bytes body = length ? m_cipher.Decrypt(m_heard++, Full(length)) : Bytes();
    m_last = Get16(head.data() + 4);
    m_heardNs = NowNs();
    switch (m_last) {
    case 0x33: {
        // The first byte says "J"; the id is what comes after it.
        std::string id(body.begin() + std::min<size_t>(1, body.size()), body.end());
        while (!id.empty() && id.back() == '\0')
            id.pop_back();
        const bool plain = std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        });
        if (id.size() < 24 || id.size() > 78 || !plain)
            throw Broken("a session id we cannot read");
        for (int i = 0; i < 2; i++)
            Send(0x36, {0, 1, 1, 0x59});
        Send(0x910, Bytes(4));
        m_sink.sessionId(id);
        break;
    }
    case 0x04: m_sink.passcode(false); break;
    case 0x05:
        if (!body.empty() && body[0])
            m_sink.passcode(true);
        break;
    case 0xfe: Send(0x1fe); break;
    case 0x01:
        if (!body.empty()) {
            m_blocking = body[0] != 0;
            if (!m_blocking)
                m_sink.blocked(false);
        }
        break;
    case 0x16:
        if (m_blocking && body.size() >= 2 && !(body[0] == 1 && body[1] == 0xff))
            m_sink.blocked(true);
        break;
    default: break;
    }
}

void Control::Send(int type, const Bytes &body) {
    std::lock_guard<std::mutex> hold(m_sending);
    if (!m_open)
        return;
    Bytes m;
    Add32(m, static_cast<uint32_t>(body.size()));
    Add16(m, type);
    Add16(m, 0);
    if (!body.empty())
        AddAll(m, m_cipher.Encrypt(m_sent++, body));
    m_line->Send(m);
}

std::string Control::Close() {
    m_closed = true;
    if (m_line)
        m_line->Stop();
    if (m_reader.joinable())
        m_reader.join();
    std::lock_guard<std::mutex> hold(m_sending);
    std::string how;
    if (m_open) {
        const int64_t begun = NowNs();
        const bool closed = m_line->Finish(300);
        how = m_gone ? "the control connection was gone already"
                     : closed ? "the control connection was closed by both after " + std::to_string((NowNs() - begun) / kMs) + " ms"
                              : "the control connection was closed by us alone";
    }
    m_open = false;
    m_line.reset();
    return how;
}

std::string Control::Last(int64_t now) const {
    char kind[16];
    std::snprintf(kind, sizeof(kind), "0x%x", m_last.load());
    return m_heardNs ? "control connection " + Span(now - m_heardNs) + " (" + kind + ")" : "control connection never";
}
