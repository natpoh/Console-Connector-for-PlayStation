//
// A DualShock 4's or a DualSense's own reports, as the console wants its pad. No system
// calls. Where the bytes stand: PROTOCOL.md, 12.
#pragma once

#include "pad_out.h"

enum class PsKind { kNone, kDualShock4, kDualSense };

PsKind PsKindOf(uint16_t vendor, uint16_t product);
const char *NameOf(PsKind k);

// What each pad was measured at in the factory: raw numbers to rad/s and g.
struct PsMeasure {
    struct Axis {
        float middle, one;
    };
    Axis turning[3], acceleration[3];
    PsMeasure();   // what they are made for
    // From the pad's own report; as made where that makes no sense.
    PsMeasure(PsKind k, bool bluetooth, const Bytes &report);
    // The reports to ask for, the last of which holds it. Over Bluetooth asking also
    // makes the pad send all that it has, not only its buttons and sticks.
    static std::vector<uint8_t> Ask(PsKind k, bool bluetooth);
};

// How the pad is held, from its turning and from where down is.
class Attitude {
public:
    void Feel(Motion *m, int64_t ns);   // fills in the orientation

private:
    float m_q[4] = {0, 0, 0, 1};
    int64_t m_last = 0;
};

class PsPad {
public:
    PsPad(PsKind k, bool bluetooth, const PsMeasure &m) : m_kind(k), m_bluetooth(bluetooth), m_measure(m) {}

    bool Take(const uint8_t *report, size_t size, int64_t ns);   // false: it says nothing of the pad's state
    const PadState &Now() const { return m_now; }
    // A pad that sends all it has does so all the time: silence means that it is away.
    bool SendsAll() const { return m_all; }
    void LetGo() {
        m_now = PadState();
        m_touches[0] = m_touches[1] = 0x80;
    }

    static Bytes Shake(PsKind k, bool bluetooth, int left, int right);   // 0 to 255 each

private:
    const PsKind m_kind;
    const bool m_bluetooth;
    const PsMeasure m_measure;
    PadState m_now;
    Attitude m_attitude;
    bool m_all = false;
    uint8_t m_touches[2] = {0x80, 0x80};
    int m_number = -1;   // of the newest touch
};
