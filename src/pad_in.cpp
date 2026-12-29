#include "pad_in.h"

#include "ps_pad.h"

#include <algorithm>

#pragma comment(lib, "xinput.lib")

namespace {

// So long an Xbox pad is touched, and the one that plays is not, before it takes over: it
// may be the same pad once more, as Steam and others show a PlayStation one, a moment ahead.
constexpr int64_t kSureNs = 100 * kMs;
constexpr int64_t kSilentNs = 500 * kMs;
constexpr int64_t kShakeAgainNs = 2 * kSecond;   // (a pad stops by itself after some seconds)

bool Touched(const PadState &p) {
    const auto away = [](int v) { return v > 8000 || v < -8000; };
    return p.buttons || p.l2 > 30 || p.r2 > 30 || away(p.lx) || away(p.ly) || away(p.rx) || away(p.ry) ||
           p.fingers[0].number >= 0 || p.fingers[1].number >= 0;
}

struct XboxPad : PadIn::One {
    XboxPad(DWORD s, const PadIn::Source &f) : One(L"xinput " + std::to_wstring(s), "Xbox gamepad", false), slot(s), source(f) {}
    bool Read(int64_t) override {
        XINPUT_STATE s = {};
        if (source.get(slot, &s) != ERROR_SUCCESS)
            return false;
        now = map.Of(s.Gamepad);
        return true;
    }
    bool Shake(int left, int right) override {
        XINPUT_VIBRATION v = {static_cast<WORD>(left * 257), static_cast<WORD>(right * 257)};
        source.set(slot, &v);
        return true;
    }
    const DWORD slot;
    const PadIn::Source &source;
    PadMap map;
};

struct PlayStationPad : PadIn::One {
    PlayStationPad(const HidFound &f, PsKind k, std::unique_ptr<HidDevice> d, const PsMeasure &m)
        : One(f.path, NameOf(k), true), kind(k), bluetooth(f.bluetooth), device(std::move(d)), pad(k, f.bluetooth, m) {}
    bool Read(int64_t ns) override {
        uint8_t b[1024];
        int n = 0;
        // All that waits: what is left behind would come late.
        for (int i = 0; i < 64 && (n = device->Read(b, sizeof(b))) > 0; i++)
            if (pad.Take(b, static_cast<size_t>(n), ns))
                heard = ns;
        if (pad.SendsAll() && ns - heard > kSilentNs)
            pad.LetGo();   // (out of reach; Windows takes its time to say so)
        now = pad.Now();
        return n >= 0;
    }
    bool Shake(int left, int right) override { return device->Write(PsPad::Shake(kind, bluetooth, left, right)); }
    const PsKind kind;
    const bool bluetooth;
    const std::unique_ptr<HidDevice> device;
    PsPad pad;
    int64_t heard = 0;
};

} // namespace

PadState PadMap::Of(const XINPUT_GAMEPAD &g) {
    static const struct {
        WORD theirs;
        PadState::Button ours;
    } same[] = {{XINPUT_GAMEPAD_DPAD_UP, PadState::kUp},       {XINPUT_GAMEPAD_DPAD_DOWN, PadState::kDown},
                {XINPUT_GAMEPAD_DPAD_LEFT, PadState::kLeft},   {XINPUT_GAMEPAD_DPAD_RIGHT, PadState::kRight},
                {XINPUT_GAMEPAD_A, PadState::kCross},          {XINPUT_GAMEPAD_B, PadState::kCircle},
                {XINPUT_GAMEPAD_X, PadState::kSquare},         {XINPUT_GAMEPAD_Y, PadState::kTriangle},
                {XINPUT_GAMEPAD_LEFT_SHOULDER, PadState::kL1}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, PadState::kR1},
                {XINPUT_GAMEPAD_LEFT_THUMB, PadState::kL3},    {XINPUT_GAMEPAD_RIGHT_THUMB, PadState::kR3}};
    PadState p;
    for (const auto &[theirs, ours] : same)
        if (g.wButtons & theirs)
            p.buttons |= 1u << ours;
    const bool back = g.wButtons & XINPUT_GAMEPAD_BACK, start = g.wButtons & XINPUT_GAMEPAD_START;
    // Once they were pressed together, neither means itself until both are let go.
    m_both = (back && start) || (m_both && (back || start));
    if (back && start)
        p.buttons |= 1u << PadState::kPs;
    else if (!m_both && back)
        p.buttons |= 1u << PadState::kTouchpad;
    else if (!m_both && start)
        p.buttons |= 1u << PadState::kOptions;
    const auto down = [](SHORT up) { return std::min(-static_cast<int>(up), 32767); };
    p.l2 = g.bLeftTrigger;
    p.r2 = g.bRightTrigger;
    p.lx = g.sThumbLX;
    p.ly = down(g.sThumbLY);
    p.rx = g.sThumbRX;
    p.ry = down(g.sThumbRY);
    return p;
}

PadIn::PadIn(Sink sink, Source source)
    : m_sink(std::move(sink)), m_source(std::move(source)), m_looking([this] { Look(); }), m_reading([this] { Run(); }) {}

PadIn::~PadIn() {
    {
        std::lock_guard<std::mutex> hold(m_lock);
        m_stop = true;
    }
    m_change.notify_all();
    m_looking.join();
    m_reading.join();
}

void PadIn::Arrived(std::unique_ptr<One> p) {
    std::lock_guard<std::mutex> hold(m_lock);
    m_known.insert(p->key);
    m_new.push_back(std::move(p));
}

// On a thread of its own: listing, opening and asking an empty XInput slot take milliseconds.
void PadIn::Look() {
    std::set<std::wstring> refused, said;   // that are no pads; that are held by others
    std::unique_lock<std::mutex> hold(m_lock);
    while (!m_stop) {
        const std::set<std::wstring> known = m_known;
        hold.unlock();
        const std::vector<HidFound> found = m_source.list();
        std::erase_if(refused, [&](const std::wstring &path) {   // (it may come back as something else)
            return std::none_of(found.begin(), found.end(), [&](const HidFound &f) { return f.path == path; });
        });
        for (const HidFound &f : found) {
            const PsKind kind = PsKindOf(f.vendor, f.product);
            if (kind == PsKind::kNone || known.count(f.path) || refused.count(f.path) || m_stop)
                continue;
            bool held = false;
            std::unique_ptr<HidDevice> d = m_source.open(f, &held);
            if (!d) {
                if (!held)
                    refused.insert(f.path);
                else if (said.insert(f.path).second)
                    m_sink.note(std::string("a ") + NameOf(kind) + " is there, but another program keeps it for itself");
                continue;
            }
            Bytes measured;
            for (const uint8_t id : PsMeasure::Ask(kind, f.bluetooth))
                measured = d->Feature(id);
            Arrived(std::make_unique<PlayStationPad>(f, kind, std::move(d), PsMeasure(kind, f.bluetooth, measured)));
        }
        XINPUT_STATE s = {};
        for (DWORD i = 0; i < XUSER_MAX_COUNT; i++)
            if (!known.count(L"xinput " + std::to_wstring(i)) && m_source.get(i, &s) == ERROR_SUCCESS)
                Arrived(std::make_unique<XboxPad>(i, m_source));
        hold.lock();
        m_change.wait_for(hold, std::chrono::seconds(1), [this] { return m_stop.load(); });
    }
}

PadIn::One *PadIn::Choose(One *playing, int64_t ns) const {
    const auto touched = [&](const One *p) { return p && p->touched == ns; };
    if (touched(playing) && playing->playStation)
        return playing;
    for (const auto &p : m_pads)
        if (p->playStation && touched(p.get()))
            return p.get();
    if (touched(playing))
        return playing;
    for (const auto &p : m_pads)
        if (touched(p.get()) && ns - p->still >= kSureNs && (!playing || ns - playing->touched >= kSureNs))
            return p.get();
    if (playing || m_pads.empty())
        return playing;
    const auto first = std::find_if(m_pads.begin(), m_pads.end(), [](const auto &p) { return p->playStation; });
    return first == m_pads.end() ? m_pads.front().get() : first->get();
}

void PadIn::Run() {
    One *playing = nullptr;
    int felt = 0;
    int64_t shaken = 0;
    for (; !m_stop; Sleep(4)) {
        const int64_t ns = NowNs();
        One *const before = playing;
        const One *fresh = nullptr;
        {
            std::lock_guard<std::mutex> hold(m_lock);
            for (auto &p : m_new) {
                p->still = ns;
                if (p->playStation)
                    fresh = p.get();
                m_pads.push_back(std::move(p));
            }
            m_new.clear();
        }
        for (size_t i = 0; i < m_pads.size();) {
            One &p = *m_pads[i];
            if (p.Read(ns)) {
                (Touched(p.now) ? p.touched : p.still) = ns;
                i++;
                continue;
            }
            if (playing == &p)
                playing = nullptr;
            if (fresh == &p)
                fresh = nullptr;
            std::lock_guard<std::mutex> hold(m_lock);
            m_known.erase(p.key);
            m_pads.erase(m_pads.begin() + static_cast<ptrdiff_t>(i));
        }
        // (one that was plugged in just now is meant to be played with)
        if (fresh && playing && playing->touched != ns)
            playing = const_cast<One *>(fresh);
        playing = Choose(playing, ns);
        if (playing != before) {
            if (felt && before && std::any_of(m_pads.begin(), m_pads.end(), [&](const auto &p) { return p.get() == before; }))
                before->Shake(0, 0);
            felt = 0;
            if (!playing)
                m_sink.state(PadState());   // all that was held is let go
            m_sink.playing(playing ? playing->name : nullptr);
        }
        if (!playing)
            continue;
        m_sink.state(playing->now);
        const int r = m_rumble;
        if ((r != felt || (r && ns - shaken > kShakeAgainNs)) && playing->Shake(r >> 8, r & 0xff)) {
            felt = r;
            shaken = ns;
        }
    }
    for (int i = 0; i < 25 && playing && felt; i++, Sleep(4))
        if (playing->Shake(0, 0))
            felt = 0;
    m_pads.clear();
}
