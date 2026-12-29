#include "pad_out.h"

#include <algorithm>
#include <cmath>

namespace {

// The console's code for each button when it is pressed, and when it is let go.
// Those that are the same say with a third byte how far.
struct Code {
    uint8_t down, up;
};
const Code kCodes[] = {
    {0x80, 0x80}, {0x81, 0x81}, {0x82, 0x82}, {0x83, 0x83}, {0x88, 0x88}, {0x89, 0x89}, {0x8a, 0x8a}, {0x8b, 0x8b},
    {0x84, 0x84}, {0x85, 0x85}, {0xaf, 0x8f}, {0xb0, 0x90}, {0xac, 0x8c}, {0xad, 0x8d}, {0xae, 0x8e}, {0xb1, 0x91}};

Bytes Event(const Code &c, bool down) {
    Bytes b = {0x80, down ? c.down : c.up};
    if (c.down == c.up)
        b.push_back(down ? 0xff : 0);
    return b;
}

Bytes Touch(uint8_t what, const PadState::Finger &f) {
    return {what, static_cast<uint8_t>(f.number), static_cast<uint8_t>(f.x >> 4), static_cast<uint8_t>(f.x << 4 | f.y >> 8), static_cast<uint8_t>(f.y)};
}

constexpr size_t kRepeated = 16;
constexpr int64_t kSoonestNs = 8 * kMs;
constexpr int64_t kLatestNs = 200 * kMs;

} // namespace

// When the last events are said again, after they were new.
const std::vector<int64_t> PadOut::kAgain = {15 * kMs, 40 * kMs, 90 * kMs, 180 * kMs};

Bytes PadOut::State(bool ps5, const PadState &p) {
    const Motion &m = p.motion;
    const auto even = [](float v, float most, int steps) {
        return static_cast<uint32_t>((static_cast<double>(std::clamp(v, -most, most)) + most) / (2.0 * most) * steps);
    };
    Bytes b = {0xa0};
    const auto low16 = [&](uint32_t v) { Add8(b, v); Add8(b, v >> 8); };
    for (const float v : m.turning)
        low16(even(v, 30, 65535));
    for (const float v : m.acceleration)
        low16(even(v, 5, 65535));
    int out = 0;
    for (int i = 1; i < 4; i++)
        if (std::fabs(m.orientation[i]) > std::fabs(m.orientation[out]))
            out = i;
    uint32_t packed = (m.orientation[out] < 0 ? 1u : 0u) | static_cast<uint32_t>(out) << 1;
    for (int i = 0, at = 3; i < 4; i++)
        if (i != out) {
            packed |= even(m.orientation[i], 0.7071f, 511) << at;
            at += 9;
        }
    low16(packed);
    low16(packed >> 16);
    for (const int v : {p.lx, p.ly, p.rx, p.ry})
        Add16(b, static_cast<uint32_t>(v));
    if (ps5)
        AddAll(b, {0, 0, 1});
    return b;
}

std::vector<Bytes> PadOut::Events(const PadState &from, const PadState &to) {
    const uint32_t changed = from.buttons ^ to.buttons;
    std::vector<Bytes> l;
    const auto buttons = [&](bool down) {
        for (int i = 0; i < 16; i++)
            if (changed >> i & 1 && static_cast<bool>(to.buttons >> i & 1) == down)
                l.push_back(Event(kCodes[i], down));
    };
    buttons(false);
    for (int i = 0; i < 2; i++) {
        const PadState::Finger &was = from.fingers[i], &is = to.fingers[i];
        if (was.number >= 0 && was.number != is.number)
            l.push_back(Touch(0xc0, was));
        if (is.number >= 0 && was != is)
            l.push_back(Touch(0xd0, is));
    }
    buttons(true);
    if (from.l2 != to.l2)
        l.push_back({0x80, 0x86, static_cast<uint8_t>(to.l2)});
    if (from.r2 != to.r2)
        l.push_back({0x80, 0x87, static_cast<uint8_t>(to.r2)});
    return l;
}

void PadOut::Set(const PadState &p, int64_t ns) {
    std::lock_guard<std::mutex> hold(m_lock);
    PadState to = p;
    // A finger that only moves is not said more often than the sticks are.
    for (int i = 0; i < 2 && ns - m_fingersNs < kSoonestNs; i++)
        if (to.fingers[i].number == m_now.fingers[i].number)
            to.fingers[i] = m_now.fingers[i];
    if (!std::equal(to.fingers, to.fingers + 2, m_now.fingers))
        m_fingersNs = ns;
    const std::vector<Bytes> fresh = Events(m_now, to);
    m_now = to;
    if (!fresh.empty()) {
        for (const Bytes &e : fresh) {
            m_recent.push_front(e);
            m_newest++;
        }
        m_recent.resize(std::min(m_recent.size(), std::max(kRepeated, fresh.size())));
        m_newestNs = ns;
        m_again = 0;
        SayEvents();
    }
    SayState(ns);
}

void PadOut::SayEvents() {
    Bytes b;
    for (const Bytes &e : m_recent)
        AddAll(b, e);
    m_send(false, m_newest, m_recent.size(), b);
}

void PadOut::Tick(int64_t ns) {
    std::lock_guard<std::mutex> hold(m_lock);
    SayState(ns);
}

void PadOut::SayState(int64_t ns) {
    if (!m_recent.empty() && m_again < kAgain.size() && ns - m_newestNs >= kAgain[m_again]) {
        m_again++;
        SayEvents();
    }
    const bool moved = m_said.lx != m_now.lx || m_said.ly != m_now.ly || m_said.rx != m_now.rx || m_said.ry != m_now.ry ||
                       m_said.motion != m_now.motion;
    const int64_t since = ns - m_saidNs;
    if (!m_saidAny || (moved && since >= kSoonestNs) || since >= kLatestNs) {
        m_send(true, m_states++, 1, State(m_ps5, m_now));
        m_said = m_now;
        m_saidAny = true;
        m_saidNs = ns;
    }
}
