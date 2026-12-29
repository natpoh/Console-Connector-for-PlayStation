#include "talk.h"

#include <algorithm>

namespace {

enum Chunk_ { kData = 0, kStart = 1, kStartAnswer = 2, kReceived = 3, kCookie = 10, kCookieAccepted = 11 };
constexpr uint32_t kWindow = 0x19000;
constexpr int64_t kAgainNs = 200 * kMs;
constexpr int64_t kGiveUpNs = 5 * kSecond;
// ... and while its pictures or sound go on coming: the game is worth more than one message.
constexpr int64_t kPatienceNs = 20 * kSecond;
constexpr int64_t kStillHereNs = 1 * kSecond;
constexpr size_t kEarly = 64;
constexpr uint32_t kAhead = 256;
constexpr size_t kLongest = 1 << 20;

uint32_t NotZero() {
    uint32_t v = 0;
    while (v == 0)
        v = Random32();
    return v;
}

// Whether `a` comes before `b`, both of 32 bits that wrap.
bool Before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }

} // namespace

Talk::Talk(const std::string &host, int port, Sink sink, const Flag &stop)
    : m_sink(std::move(sink)), m_stop(stop), m_own(NotZero()), m_heardNs(NowNs()), m_number(m_own) {
    m_socket.Connect(host, port);
    m_socket.Room(1 << 21);   // (a picture's units come all at once)
    m_socket.DoNotCut();
}

// ── the opening ─────────────────────────────────────────────────────────────

void Talk::Open() {
    Bytes ours;
    Add32(ours, m_own);
    Add32(ours, kWindow);
    Add16(ours, 100);
    Add16(ours, 100);
    Add32(ours, m_own);
    const Bytes answer = Shake(kStart, ours, kStartAnswer, 48);
    m_other = Get32(answer.data());
    m_expected = m_origin = Get32(answer.data() + 12);
    Shake(kCookie, Bytes(answer.begin() + 16, answer.begin() + 48), kCookieAccepted, 0);
    m_listener = std::thread([this] { Listen(); });
    SetThreadPriority(m_listener.native_handle(), THREAD_PRIORITY_HIGHEST);
}

Bytes Talk::Shake(int type, const Bytes &content, int wanted, size_t least) {
    const Bytes m = Chunk(type, 0, content);
    Bytes d(2048);
    for (int i = 0; i < 3; i++) {
        const int64_t end = NowNs() + kGiveUpNs / 3;
        Put(m);
        while (NowNs() < end) {
            if (m_stop || m_closed)
                throw Broken("given up");
            int n = -1;
            try {
                n = m_socket.Receive(d.data(), d.size(), 50);
            } catch (const Refused &) {
                Sleep(500);   // (it may not listen yet)
                break;
            }
            if (n < 1 || (d[0] & 15) != 0 || !Fits(d.data(), n) || d[13] != wanted || n - 17u < least)
                continue;
            return Bytes(d.begin() + 17, d.begin() + n);
        }
    }
    throw Broken("no answer to the start of a stream");
}

Bytes Talk::Chunk(int type, int flags, const Bytes &content) const {
    Bytes m(17);
    Set32(&m[1], m_other);
    m[13] = static_cast<uint8_t>(type);
    m[14] = static_cast<uint8_t>(flags);
    Set16(&m[15], static_cast<uint32_t>(content.size() + 4));
    AddAll(m, content);
    return m;
}

bool Talk::Fits(const uint8_t *d, size_t length) const {
    return length >= 17 && Get32(d + 1) == m_own && Get16(d + 15) == length - 17 + 4;
}

void Talk::Keys(std::unique_ptr<WayKeys> toConsole, std::unique_ptr<WayKeys> fromConsole) {
    {
        std::lock_guard<std::mutex> hold(m_out);
        m_toConsole = std::move(toConsole);
    }
    std::lock_guard<std::mutex> hold(m_into);
    m_fromConsole = std::move(fromConsole);
    for (Bytes &d : m_early)
        Take(d.data(), d.size());
    m_early.clear();
}

// ── out ─────────────────────────────────────────────────────────────────────

// Fills in the position and the check value of a chunk or a report. Under m_out.
void Talk::Seal(Bytes &m, size_t checkAt, size_t positionAt) {
    if (!m_toConsole)
        return;
    const uint64_t p = m_position;
    m_position += (m.size() + 15) / 16 * 16;
    const uint32_t check = m_toConsole->Check(p, m.data(), m.size());
    Set32(&m[positionAt], static_cast<uint32_t>(p));
    Set32(&m[checkAt], check);
}

void Talk::Put(const Bytes &m) {
    try {
        m_socket.Send(m.data(), m.size());
    } catch (const Broken &) {
        // (a full queue or a moment without Wi-Fi: what matters is sent again)
    }
}

uint32_t Talk::Send(int channel, const Fields &message) {
    const Bytes &m = message.Out();
    std::lock_guard<std::mutex> hold(m_out);
    size_t at = 0;
    uint32_t last;
    do {
        Bytes b;
        Add32(b, m_number);
        Add16(b, channel);
        Add16(b, 0);
        if (at == 0)
            Add8(b, kMessage);
        const size_t n = std::min(m.size() - at, m_largest - 17 - b.size());
        b.insert(b.end(), m.begin() + at, m.begin() + at + n);
        at += n;
        Bytes d = Chunk(kData, at == m.size() ? 1 : 0, b);
        Seal(d, 5, 9);
        Put(d);
        const int64_t now = NowNs();
        last = m_number++;
        m_waiting.push_back({last, std::move(d), now, now});
    } while (at < m.size());
    return last;
}

bool Talk::Confirmed(uint32_t sent) {
    std::lock_guard<std::mutex> hold(m_out);
    return m_waiting.empty() || Before(sent, m_waiting.front().number);
}

void Talk::Report(uint32_t received, uint32_t lost) {
    std::lock_guard<std::mutex> hold(m_out);
    if (!m_toConsole)
        return;
    Bytes m(15);
    m[0] = 5;
    Set16(&m[3], received);
    Set16(&m[5], lost);
    Seal(m, 7, 11);
    Put(m);
}

void Talk::Pad(bool state, uint32_t sequence, size_t items, const Bytes &content) {
    std::lock_guard<std::mutex> hold(m_out);
    if (!m_toConsole)
        return;
    const uint64_t p = m_position;
    m_position += (content.size() + 16 + 15) / 16 * 16;
    Bytes m(12);
    m[0] = state ? 6 : 1;
    Set16(&m[1], sequence);
    m[3] = static_cast<uint8_t>(items - 1);
    Set32(&m[4], static_cast<uint32_t>(p));
    AddAll(m, content);
    m_toConsole->Turn(p, m.data() + 12, content.size());
    Set32(&m[8], m_toConsole->Check(p, m.data(), m.size()));
    Put(m);
}

int64_t Talk::UnconfirmedNs() {
    std::lock_guard<std::mutex> hold(m_out);
    return m_waiting.empty() ? 0 : NowNs() - m_waiting.front().first;
}

void Talk::Tick() {
    const int64_t now = NowNs();
    const bool heard = now - m_heardNs < kStillHereNs;
    bool lost;
    {
        std::lock_guard<std::mutex> hold(m_out);
        for (Sent &s : m_waiting)
            if (now - s.last > kAgainNs) {
                s.last = now;
                Put(s.m);
            }
        lost = !m_waiting.empty() && now - m_waiting.front().first > (heard ? kPatienceNs : kGiveUpNs);
    }
    if (lost)
        m_sink.gone(heard ? "the console goes on, but does not confirm what it is told" : "the console confirms nothing");
}

// ── in ──────────────────────────────────────────────────────────────────────

void Talk::Listen() {
    Bytes d(2048);
    while (!m_closed)
        try {
            const int n = m_socket.Receive(d.data(), d.size(), 50);
            if (n < 1)
                continue;
            std::lock_guard<std::mutex> hold(m_into);
            Take(d.data(), n);
        } catch (const Refused &e) {
            // One such word is no reason to end a game in which the console is still heard.
            m_refusals++;
            if (m_closed)
                return;
            if (NowNs() - m_heardNs < kStillHereNs) {
                Sleep(5);
                continue;
            }
            m_sink.gone(e.what());
            return;
        } catch (const std::exception &e) {
            if (!m_closed)
                m_sink.gone(e.what());
            return;
        }
}

void Talk::Take(uint8_t *d, size_t length) {
    if (length < 1)
        return;
    switch (d[0] & 15) {
    case 0:
        if (!Fits(d, length))
            return;
        if (m_fromConsole && Right(d, length, 5, 9, true) < 0) {
            // One from before the keys, sent again: our word that it came was lost.
            if (length >= 21 && d[13] == kData && Get32(d + 5) == 0 && Get32(d + 9) == 0 && Before(Get32(d + 17), m_expected))
                Confirm();
            else
                m_wrong++;
            return;
        }
        m_heardNs = NowNs();
        if (d[13] == kData)
            Data(d, length);
        else if (d[13] == kReceived && length >= 21) {
            const uint32_t upTo = Get32(d + 17);
            std::lock_guard<std::mutex> hold(m_out);
            while (!m_waiting.empty() && !Before(upTo, m_waiting.front().number))
                m_waiting.pop_front();
        }
        return;
    case 2:
    case 3: {
        if (length < 18)
            return;
        if (!m_fromConsole) {
            // Of a stream that has no keys yet they wait; a link test has none at all.
            m_sink.media(d, length, -1);
            if (m_early.size() < kEarly)
                m_early.emplace_back(d, d + length);
            return;
        }
        const int64_t position = Right(d, length, 10, 14, false);
        if (position < 0)
            return void(m_wrong++);
        m_heardNs = NowNs();
        m_sink.media(d, length, position);
        return;
    }
    default: return;
    }
}

// The position where the check value is right, else -1, and nothing has changed.
int64_t Talk::Right(uint8_t *d, size_t length, size_t checkAt, size_t positionAt, bool hidePosition) {
    const uint32_t check = Get32(d + checkAt), low = Get32(d + positionAt);
    const uint64_t position = m_positions.Of(low);
    Set32(d + checkAt, 0);
    if (hidePosition)
        Set32(d + positionAt, 0);
    const uint32_t is = m_fromConsole->Check(position, d, length);
    Set32(d + checkAt, check);
    Set32(d + positionAt, low);
    if (is != check)
        return -1;
    m_positions.Accepted(position);
    return static_cast<int64_t>(position);
}

void Talk::Confirm() {
    Bytes b;
    Add32(b, m_expected - 1);
    Add32(b, kWindow);
    Add32(b, 0);
    std::lock_guard<std::mutex> hold(m_out);
    Bytes m = Chunk(kReceived, 0, b);
    Seal(m, 5, 9);
    Put(m);
}

void Talk::Data(const uint8_t *d, size_t length) {
    if (length < 25)
        return;
    const uint32_t n = Get32(d + 17);
    if (n - m_expected <= kAhead)
        m_ahead[n - m_origin] = {d[14], Bytes(d + 21, d + length)};
    for (auto it = m_ahead.find(m_expected - m_origin); it != m_ahead.end(); it = m_ahead.find(m_expected - m_origin)) {
        Piece p = std::move(it->second);
        m_ahead.erase(it);
        m_expected++;
        Whole(p);
    }
    Confirm();
}

// A piece begins with its channel and two zeros; the first of a message goes on with the message's kind.
void Talk::Whole(Piece &p) {
    m_building.insert(m_building.end(), p.content.begin() + 4, p.content.end());
    if (m_building.size() > kLongest)
        throw Broken("a message without an end");
    if (!(p.flags & 1))
        return;
    const Bytes m = std::move(m_building);
    m_building.clear();
    if (!m.empty())
        m_sink.message(m[0], Bytes(m.begin() + 1, m.end()));
}

void Talk::Close() {
    m_closed = true;
    if (m_listener.joinable())
        m_listener.join();
}
