#include "ps_pad.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kRad = 3.14159265f / 180;

int Signed16(const uint8_t *p) { return static_cast<int16_t>(p[0] | p[1] << 8); }

// 0 to 255 with the middle at 128, to all of 16 bits.
int Stick(uint8_t v) { return v >= 128 ? (v - 128) * 32767 / 127 : (v - 128) * 256; }

uint32_t Crc32(uint8_t first, const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffff;
    const auto add = [&](uint8_t b) {
        c ^= b;
        for (int i = 0; i < 8; i++)
            c = c >> 1 ^ (c & 1 ? 0xedb88320 : 0);
    };
    add(first);
    for (size_t i = 0; i < n; i++)
        add(p[i]);
    return ~c;
}

// Where things stand, counted from the sticks. The short one is what both pads send over
// Bluetooth until they are asked for more.
struct Layout {
    size_t l2, buttons, turning, acceleration, touches, size;
};
constexpr Layout kDs4 = {7, 4, 12, 18, 34, 42}, kDualSense = {4, 7, 15, 21, 32, 40}, kShort = {7, 4, 0, 0, 0, 9};

} // namespace

PsKind PsKindOf(uint16_t vendor, uint16_t product) {
    if (vendor != 0x054c)
        return PsKind::kNone;
    switch (product) {
    case 0x05c4:   // the first DualShock 4
    case 0x09cc:   // the second
        return PsKind::kDualShock4;
    case 0x0ce6:
    case 0x0df2:   // DualSense Edge
        return PsKind::kDualSense;
    default:
        return PsKind::kNone;   // (Sony's USB receiver too: it speaks with no pad there as well)
    }
}

const char *NameOf(PsKind k) { return k == PsKind::kDualShock4 ? "DualShock 4" : k == PsKind::kDualSense ? "DualSense" : ""; }

PsMeasure::PsMeasure() {
    for (Axis &a : turning)
        a = {0, kRad / 16};
    for (Axis &a : acceleration)
        a = {0, 1.0f / 8192};
}

PsMeasure::PsMeasure(PsKind k, bool bluetooth, const Bytes &report) : PsMeasure() {
    if (report.size() < 35)
        return;
    const auto at = [&](size_t i) { return static_cast<float>(Signed16(&report[i])); };
    PsMeasure m;
    const bool apart = k == PsKind::kDualShock4 && bluetooth;   // (first the three most, then the three least)
    for (size_t i = 0; i < 3; i++) {
        const float middle = at(1 + 2 * i), most = at(apart ? 7 + 2 * i : 7 + 4 * i), least = at(apart ? 13 + 2 * i : 9 + 4 * i);
        m.turning[i] = {middle, (at(19) + at(21)) / (std::fabs(most - middle) + std::fabs(least - middle)) * kRad};
        const float up = at(23 + 4 * i), down = at(25 + 4 * i);
        m.acceleration[i] = {(up + down) / 2, 2 / (up - down)};
    }
    // (a copy of a pad may say anything; also what is no number fails here)
    const auto sound = [](const Axis &a, const Axis &made) { return std::fabs(a.middle) <= 1024 && std::fabs(a.one / made.one - 1) <= 0.5f; };
    for (int i = 0; i < 3; i++)
        if (!sound(m.turning[i], turning[i]) || !sound(m.acceleration[i], acceleration[i]))
            return;
    *this = m;
}

std::vector<uint8_t> PsMeasure::Ask(PsKind k, bool bluetooth) {
    if (k == PsKind::kDualSense)
        return {0x05};
    return bluetooth ? std::vector<uint8_t>{0x02, 0x05} : std::vector<uint8_t>{0x02};
}

void Attitude::Feel(Motion *m, int64_t ns) {
    const float *a = m->acceleration;
    const float g = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    const bool steady = std::fabs(g - 1) < 0.15f;   // (else a hand moves it, and it says nothing of where down is)
    float *q = m_q;
    const auto whole = [&] {
        const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        for (int i = 0; i < 4; i++)
            q[i] /= n;
    };
    if (!m_last && steady) {
        // The shortest way from the pad's up to the world's, which is y.
        const float up = a[1] / g;
        if (up > -0.99f) {
            q[0] = -a[2] / g;
            q[1] = 0;
            q[2] = a[0] / g;
            q[3] = 1 + up;
            whole();
        }
    }
    const float dt = m_last ? static_cast<float>(std::min<int64_t>(ns - m_last, 50 * kMs)) / kSecond : 0;
    m_last = ns;
    float w[3] = {m->turning[0], m->turning[1], m->turning[2]};
    if (steady) {
        // Where up is in the pad by what is known; the two are drawn together within about a second.
        const float up[3] = {2 * (q[0] * q[1] + q[2] * q[3]), 1 - 2 * (q[0] * q[0] + q[2] * q[2]), 2 * (q[1] * q[2] - q[0] * q[3])};
        w[0] += (a[1] * up[2] - a[2] * up[1]) / g;
        w[1] += (a[2] * up[0] - a[0] * up[2]) / g;
        w[2] += (a[0] * up[1] - a[1] * up[0]) / g;
    }
    const float x = w[0] * dt / 2, y = w[1] * dt / 2, z = w[2] * dt / 2;
    const float p[4] = {q[0], q[1], q[2], q[3]};
    q[0] = p[0] + p[3] * x + p[1] * z - p[2] * y;
    q[1] = p[1] + p[3] * y + p[2] * x - p[0] * z;
    q[2] = p[2] + p[3] * z + p[0] * y - p[1] * x;
    q[3] = p[3] - p[0] * x - p[1] * y - p[2] * z;
    whole();
    std::copy_n(q, 4, m->orientation);
}

bool PsPad::Take(const uint8_t *report, size_t size, int64_t ns) {
    const bool ds4 = m_kind == PsKind::kDualShock4;
    if (!size)
        return false;
    size_t from = 1;
    const Layout *l = ds4 ? &kDs4 : &kDualSense;
    if (report[0] == 0x01) {
        // (over Bluetooth it may be as long as a full one, with nothing in the rest)
        if (m_bluetooth || size < 64)
            l = &kShort;
    } else if (m_bluetooth && ds4 && report[0] >= 0x11 && report[0] <= 0x19 && size > 1 && report[1] & 0x80) {
        from = 3;
    } else if (m_bluetooth && !ds4 && report[0] == 0x31) {
        from = 2;
    } else {
        return false;
    }
    if (size < from + l->size)
        return false;
    const uint8_t *p = report + from, *b = p + l->buttons;

    PadState s;
    s.lx = Stick(p[0]);
    s.ly = Stick(p[1]);
    s.rx = Stick(p[2]);
    s.ry = Stick(p[3]);
    s.l2 = p[l->l2];
    s.r2 = p[l->l2 + 1];
    // (a pad that has them as buttons only)
    if (b[1] & 0x04 && !s.l2)
        s.l2 = 255;
    if (b[1] & 0x08 && !s.r2)
        s.r2 = 255;
    const auto put = [&](bool pressed, PadState::Button button) { s.buttons |= pressed ? 1u << button : 0; };
    const int hat = b[0] & 0x0f;   // clockwise from up, 8 is let go
    put(hat == 7 || hat == 0 || hat == 1, PadState::kUp);
    put(hat >= 1 && hat <= 3, PadState::kRight);
    put(hat >= 3 && hat <= 5, PadState::kDown);
    put(hat >= 5 && hat <= 7, PadState::kLeft);
    static const struct {
        int byte, bit;
        PadState::Button button;
    } kButtons[] = {{0, 0x10, PadState::kSquare}, {0, 0x20, PadState::kCross},   {0, 0x40, PadState::kCircle}, {0, 0x80, PadState::kTriangle},
                    {1, 0x01, PadState::kL1},     {1, 0x02, PadState::kR1},      {1, 0x10, PadState::kShare},  {1, 0x20, PadState::kOptions},
                    {1, 0x40, PadState::kL3},     {1, 0x80, PadState::kR3},      {2, 0x01, PadState::kPs},     {2, 0x02, PadState::kTouchpad}};
    for (const auto &[byte, bit, button] : kButtons)
        put(b[byte] & bit, button);

    m_all = l != &kShort;
    if (m_all) {
        for (size_t i = 0; i < 2; i++) {
            const uint8_t *t = p + l->touches + 4 * i;
            const bool down = !(t[0] & 0x80) && (t[0] | t[1] | t[2] | t[3]);   // (all 0: a made-up pad that has no touchpad)
            if (down && (m_touches[i] & 0x80 || m_touches[i] != t[0]))
                m_number = (m_number + 1) & 0x7f;
            if (down) {
                const int x = t[1] | (t[2] & 0x0f) << 8, y = t[2] >> 4 | t[3] << 4;
                s.fingers[i].number = m_touches[i] == t[0] ? m_now.fingers[i].number : m_number;
                s.fingers[i].x = std::min(x, PadState::kTouchWidth - 1);
                s.fingers[i].y = std::min(ds4 ? y : y * PadState::kTouchHeight / 1080, PadState::kTouchHeight - 1);
            }
            m_touches[i] = down ? t[0] : 0x80;
        }
        const uint8_t *t = p + l->turning, *a = p + l->acceleration;
        if (Signed16(a) || Signed16(a + 2) || Signed16(a + 4)) {   // (there is always some)
            for (int i = 0; i < 3; i++) {
                s.motion.turning[i] = (static_cast<float>(Signed16(t + 2 * i)) - m_measure.turning[i].middle) * m_measure.turning[i].one;
                s.motion.acceleration[i] = (static_cast<float>(Signed16(a + 2 * i)) - m_measure.acceleration[i].middle) * m_measure.acceleration[i].one;
            }
            m_attitude.Feel(&s.motion, ns);
        }
    }
    m_now = s;
    return true;
}

Bytes PsPad::Shake(PsKind k, bool bluetooth, int left, int right) {
    const uint8_t strong = static_cast<uint8_t>(left), weak = static_cast<uint8_t>(right);
    Bytes b;
    if (k == PsKind::kDualShock4 && !bluetooth) {
        b.resize(32);
        b[0] = 0x05;
        b[1] = 0x01;   // it is about the motors only: the light stays
        b[4] = weak;
        b[5] = strong;
        return b;
    }
    if (k == PsKind::kDualSense && !bluetooth) {
        b.resize(48);
        b[0] = 0x02;
        b[1] = 0x03;   // as older pads shake, which every firmware knows
        b[3] = weak / 2;
        b[4] = strong / 2;
        return b;
    }
    b.resize(78);
    if (k == PsKind::kDualShock4) {
        b[0] = 0x11;
        b[1] = 0xc4;   // a report every 4 ms
        b[3] = 0x01;
        b[6] = weak;
        b[7] = strong;
    } else {
        b[0] = 0x31;
        b[2] = 0x10;
        b[3] = 0x03;
        b[5] = weak / 2;
        b[6] = strong / 2;
    }
    const uint32_t crc = Crc32(0xa2, b.data(), 74);
    for (int i = 0; i < 4; i++)
        b[74 + i] = static_cast<uint8_t>(crc >> 8 * i);
    return b;
}
