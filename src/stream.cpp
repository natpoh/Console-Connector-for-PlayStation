#include "stream.h"

#include "log.h"

#include <algorithm>

namespace {

// The messages, by their type.
enum { kOpen = 0, kOpenAnswer = 1, kAlive = 3, kBrokenPictures = 5, kGoodbye = 8, kDescription = 13, kDescriptionCame = 14, kPadIsIn = 21, kKeyPicture = 25 };

constexpr int64_t kSilenceNs = 8 * kSecond;

const char *kRestart = "Restart the console if it happens again";
Trouble BrokeOff() { return Trouble("The connection to the console broke off", "Check that it is on, and the network"); }

} // namespace

std::string Stream::LaunchText(const Dialect &d, const Wish &w, const Link &link, const Bytes &own) {
    const auto n = [](int64_t v) { return std::to_string(v); };
    return R"({"sessionId":"sessionId4321",)"
           R"("streamResolutions":[{"resolution":{"width":)" + n(w.Width()) + R"(,"height":)" + n(w.height) +
           R"(},"maxFps":)" + n(w.fps) + R"(,"score":10}],)"
           R"("network":{"bwKbpsSent":)" + n(w.Kbps()) + R"(,"bwLoss":0.001000,"mtu":)" + n(link.toUs) +
           R"(,"rtt":)" + n((link.rttUs + 999) / 1000) + R"(,"ports":[53,2053]},)"
           R"("slotId":1,)"
           R"("appSpecification":{"minFps":30,"minBandwidth":0,"extTitleId":"ps3","version":1,"timeLimit":1,"startTimeout":100,"afkTimeout":100,"afkTimeoutDisconnect":100},)"
           R"("konan":{"ps3AccessToken":"accessToken","ps3RefreshToken":"refreshToken"},)"
           R"("requestGameSpecification":{"model":"bravia_tv","platform":"android","audioChannels":"5.1","language":"sp","acceptButton":"X","connectedControllers":["xinput","ds3","ds4"],"yuvCoefficient":"bt601","videoEncoderProfile":"hw4.1","audioEncoderProfile":"audio1")" +
           (d.ps5 ? R"(,"adaptiveStreamMode":"resize")" : "") +
           R"(},"userProfile":{"onlineId":"psnId","npId":"npId","region":"US","languagesUsed":["en","jp"]})" +
           (d.ps5 ? R"(,"videoCodec":"avc","dynamicRange":"SDR")" : "") +
           R"(,"handshakeKey":")" + Base64(own) + R"("})";
}

Bytes Stream::SoundHeader(int channels, int rate, int samples) {
    Bytes b = {static_cast<uint8_t>(channels), 16};
    Add32(b, rate);
    Add32(b, samples);
    Add32(b, 1);
    return b;
}

Stream::Stream(const std::string &host, const Dialect &d, std::string id, const PortCipher &cipher, const Link &link, const Wish &wish,
               const GameSink &sink, Gate &gate)
    : m_d(d), m_id(std::move(id)), m_cipher(cipher), m_link(link), m_wish(wish), m_sink(sink), m_gate(gate),
      m_pictures({[this](Bytes data, int size) { Picture(std::move(data), size); },
                  [this](uint32_t first, uint32_t last) { Lost(first, last); }}),
      m_sounds([this](const Bytes &p) { m_sink.sound(p); }),
      m_talk(host, kPort,
             {[this](int kind, const Bytes &m) { Message(kind, m); },
              [this](uint8_t *m, size_t length, int64_t position) {
                  if (position >= 0)
                      Media(m, length, position);
              },
              [this](const std::string &why) {
                  m_gate.End(BrokeOff(), "stream: " + why);
              }},
             gate.over),
      m_pad(d.ps5, [this](bool state, uint32_t sequence, size_t items, const Bytes &content) { m_talk.Pad(state, sequence, items, content); }) {
    m_talk.Largest(std::min(link.toUs, link.fromUs) - 50);
}

// ── the opening ─────────────────────────────────────────────────────────────

void Stream::Open() {
    m_talk.Open();
    m_open = true;
    Every(20, [this] { m_talk.Tick(); });
    m_clock = std::thread([this] { Clock(); });

    const Bytes own = RandomBytes(16);
    const KeyPair pair;
    Bytes text = ToBytes(LaunchText(m_d, m_wish, m_link, own));
    text.push_back(0);
    const Bytes ours = pair.Public();
    m_talk.Send(1, Fields().Put(1, kOpen).Put(2, Fields().Put(1, m_d.Stream()).Put(2, m_id).Put(3, Base64(m_cipher.HideLaunch(text)))
                                                      .Put(4, Bytes(4)).Put(5, ours).Put(6, Hmac(own, {ours}))));
    m_gate.Await(5000, kRestart, [this] { return m_answer.has_value(); });
    if (!m_answer->Yes(4))
        throw Trouble("The console speaks another version of the stream", "Update its system software");
    if (!m_answer->Yes(3))
        throw Trouble("The console did not take our key", "Try again");
    const Bytes *theirs = m_answer->Find(8), *signature = m_answer->Find(9);
    if (!theirs)
        throw Trouble("The console sent no key", "Try again");
    if (!signature || *signature != Hmac(own, {*theirs}))
        throw Trouble("The console's key is not signed as it should be", "Report this");
    Bytes shared;
    try {
        shared = pair.With(*theirs);
    } catch (const Broken &) {
        throw Trouble("The console's key is not one we can use", "Report this");
    }
    // Pictures may be waiting for the keys, and they need the sizes first: so those come before.
    m_gate.Await(5000, kRestart, [this] { return m_description.has_value(); });
    m_sink.connected();
    Describe(*m_description);
    m_talk.Keys(std::make_unique<WayKeys>(shared, own, 2), std::make_unique<WayKeys>(shared, own, 3));
    m_talk.Send(9, Fields().Put(1, kDescriptionCame));
    // A DualShock 4, to a PS5 too: a DualSense's vibration comes as sound.
    m_talk.Send(1, Fields().Put(1, kPadIsIn).Put(22, Fields().Put(2, true).Put(3, 2)));
    m_talk.Send(1, Fields().Put(1, kDescription).Put(15, Fields().Put(2, SoundHeader(1, 48000, 480))));
    Every(1000, [this] { if (!m_leaving) m_talk.Send(1, Fields().Put(1, kAlive)); });
    Every(200, [this] { Report(); });
    Every(4, [this] { if (!m_leaving) m_pad.Tick(NowNs()); });
    Every(8, [this] {
        std::lock_guard<std::mutex> hold(m_picturing);
        m_pictures.Flow(NowNs());
    });
    Every(250, [this] { Watch(); });
}

void Stream::Every(int64_t ms, std::function<void()> f) {
    std::lock_guard<std::mutex> hold(m_ticking);
    m_tasks.push_back({ms * kMs, NowNs() + ms * kMs, std::move(f)});
}

void Stream::Clock() {
    std::unique_lock<std::mutex> hold(m_ticking);
    while (!m_closed) {
        for (size_t i = 0; i < m_tasks.size(); i++) {
            const int64_t now = NowNs();
            if (now < m_tasks[i].nextNs)
                continue;
            m_tasks[i].nextNs = std::max(m_tasks[i].nextNs + m_tasks[i].everyNs, now);
            const std::function<void()> f = m_tasks[i].f;
            hold.unlock();
            f();
            hold.lock();
        }
        m_tick.wait_for(hold, std::chrono::milliseconds(2));
    }
}

void Stream::Describe(const ReadFields &m) {
    const auto f = m.Inner(15);
    if (f)
        for (const ReadFields &s : f->All(1))
            m_sizes.push_back({static_cast<int>(s.Number(1, 0)), static_cast<int>(s.Number(2, 0)), s.Find(3) ? *s.Find(3) : Bytes()});
    const Bytes *sound = f ? f->Find(2) : nullptr;
    if (m_sizes.empty() || !sound || sound->size() < 10)
        throw Trouble("The console's description of the stream is not one we can read", "Report this");
    for (const Size &s : m_sizes)
        m_sink.note("a size of the stream: " + std::to_string(s.width) + "x" + std::to_string(s.height));
    m_sink.soundFormat(Get32(&(*sound)[2]), (*sound)[0], Get32(&(*sound)[6]));
}

// ── what comes; one thread at a time, Talk's ────────────────────────────────

void Stream::Message(int kind, const Bytes &m) {
    if (kind == Talk::kRumble) {
        if (m.size() >= 3)
            m_sink.rumble(m[1], m[2]);
        return;
    }
    if (kind != Talk::kMessage)
        return;
    try {
        const ReadFields f(m);
        m_message = static_cast<int>(f.Number(1));
        switch (f.Number(1)) {
        case kOpenAnswer:
            m_gate.Change([&] { m_answer = f.Inner(3); });
            break;
        case kDescription:
            m_gate.Change([&] { if (!m_description) m_description = f; });
            break;
        case kGoodbye: {
            const auto g = f.Inner(10);
            const std::string why = g ? g->Text(1) : "";
            m_goodbyeNs = NowNs();
            m_gate.End(why == "Server shutting down" ? Trouble("The console was switched off")
                                                     : Trouble("The console ended the session", "Start it again"),
                       "the console said goodbye: " + why.substr(0, 80));
            break;
        }
        default: break;
        }
    } catch (const Broken &e) {
        m_sink.note(std::string("a message we cannot read: ") + e.what());
    }
}

void Stream::Media(uint8_t *d, size_t length, uint64_t position) {
    const bool picture = (d[0] & 15) == 2;
    (picture ? m_pictureNs : m_soundNs) = NowNs();
    const size_t at = (picture ? 21 : m_d.ps5 ? 20 : 19) + (d[0] & 16 ? 3 : 0);
    if (length <= at)
        return;
    {
        std::lock_guard<std::mutex> hold(m_counting);
        (picture ? m_pictureCount : m_soundCount).One(Get16(d + 1));
    }
    m_talk.FromConsole().Turn(position, d + at, length - at);
    if (picture) {
        std::lock_guard<std::mutex> hold(m_picturing);
        m_pictures.Unit(d, at, length - at, NowNs());
    } else if (d[9] == 5 && !(m_d.ps5 && d[19] == 2)) {
        m_sounds.Units(d, at, length - at);
    }
}

void Stream::Picture(Bytes data, int size) {
    const bool key = IsKeyPicture(data);
    m_here++;
    m_sink.came(data.size());
    if (m_needKey && !key)
        return AskForKeyPicture();
    m_needKey = false;
    if (size < static_cast<int>(m_sizes.size()))
        m_sink.video(key, m_sizes[size].sets, std::move(data));
}

void Stream::Lost(uint32_t first, uint32_t last) {
    m_talk.Send(2, Fields().Put(1, kBrokenPictures).Put(6, Fields().Put(1, first).Put(2, last)));
    m_sink.lost(((last - first) & 0xffff) + 1);
    // What builds on them would show their damage: nothing until one that stands on its own.
    // (the one that was asked for may be among them)
    m_needKey = true;
    AskForKeyPicture(kSecond / 4);
}

void Stream::WantKeyPicture() {
    m_needKey = true;
    AskForKeyPicture();
}

void Stream::AskForKeyPicture(int64_t notWithinNs) {
    const int64_t now = NowNs();
    if (m_askedNs && now - m_askedNs < notWithinNs)
        return;
    m_askedNs = now;
    m_talk.Send(2, Fields().Put(1, kKeyPicture));
}

// ── what goes out by the clock ──────────────────────────────────────────────

void Stream::Count::One(uint32_t number) {
    const int64_t v = m_numbers.Of(number);
    if (m_highest < 0)
        m_reported = v - 1;
    m_highest = std::max(m_highest, v);
    m_here++;
}

void Stream::Count::Take(uint32_t &came, uint32_t &lost) {
    if (m_highest < 0)
        return;
    came += m_here;
    lost += static_cast<uint32_t>(std::clamp<int64_t>(m_highest - m_reported - m_here, 0, 0xffff));
    m_reported = m_highest;
    m_here = 0;
}

void Stream::Report() {
    uint32_t came = 0, lost = 0;
    {
        std::lock_guard<std::mutex> hold(m_counting);
        m_pictureCount.Take(came, lost);
        m_soundCount.Take(came, lost);
    }
    m_talk.Report(came, lost);
}

void Stream::Watch() {
    const int64_t now = NowNs(), picture = m_pictureNs;
    if (m_stalledNs && picture > m_stalledNs) {
        m_sink.note("pictures come again, after " + Span(picture - m_stalledNs));
        m_stalledNs = 0;
    } else if (!m_stalledNs && picture && now - picture > kSecond) {
        m_stalledNs = picture;
        m_sink.note("no picture comes; last from the console: " + Last(now));
    }
    if (const int64_t waits = m_talk.UnconfirmedNs(); m_deaf != (waits > 2 * kSecond)) {
        m_deaf = !m_deaf;
        m_sink.note(m_deaf ? "a message is not confirmed; last from the console: " + Last(now) : "all messages are confirmed again");
    }
    if (m_needKey && m_askedNs)
        AskForKeyPicture();
    if (NowNs() - m_talk.HeardNs() > kSilenceNs) {
        m_gate.End(BrokeOff(), "nothing was heard for 8 s");
    }
}

std::string Stream::Goodbye() {
    if (!m_open)
        return "";
    const int64_t begun = NowNs();
    const auto after = [&](int64_t ns) { return std::to_string(std::max<int64_t>(ns - begun, 0) / kMs) + " ms"; };
    m_leaving = true;
    const uint32_t sent = m_talk.Send(1, ::Goodbye("Client Disconnecting"));
    for (int i = 0; i < 50 && !m_talk.Confirmed(sent); i++)
        Sleep(10);
    if (!m_talk.Confirmed(sent))
        return "our goodbye was not confirmed";
    // (its own is not waited for: the sooner the control connection is closed too, the better)
    return "our goodbye was confirmed after " + after(NowNs()) + (m_goodbyeNs ? ", its own came" : ", its own did not come yet");
}

std::string Stream::Last(int64_t now) const {
    const auto ago = [&](const char *what, int64_t ns) { return std::string(what) + (ns ? " " + Span(now - ns) + " ago, " : " never, "); };
    return ago("picture", m_pictureNs) + ago("sound", m_soundNs) + ago("anything on the stream", m_talk.HeardNs()) + "message " +
           std::to_string(m_message) + " the last, " + std::to_string(m_here) + " pictures in all, " + std::to_string(m_talk.Wrong()) +
           " datagrams with a wrong check value, " + std::to_string(m_talk.Refusals()) + " refusals by the network";
}

void Stream::Close() {
    {
        std::lock_guard<std::mutex> hold(m_ticking);
        m_closed = true;
    }
    m_tick.notify_all();
    if (m_clock.joinable())
        m_clock.join();
    m_talk.Close();
}
