//
// The gamepad as the console wants it: the sticks and how it is moved as a state,
// the newest of which wins, and everything else as numbered events. PROTOCOL.md, 12.
#pragma once

#include "bytes.h"

#include <deque>
#include <functional>
#include <mutex>

// Turning, rad/s; acceleration, g; orientation, x y z w. As made: a pad that lies still.
struct Motion {
    float turning[3] = {0, 0, 0}, acceleration[3] = {0, 1, 0}, orientation[4] = {0, 0, 0, 1};
    bool operator==(const Motion &) const = default;
};

struct PadState {
    enum Button {
        kUp, kDown, kLeft, kRight, kCross, kCircle, kSquare, kTriangle,
        kL1, kR1, kL3, kR3, kOptions, kShare, kPs, kTouchpad
    };
    uint32_t buttons = 0;     // bits, by the names above
    int l2 = 0, r2 = 0;       // 0 to 255
    int lx = 0, ly = 0, rx = 0, ry = 0;   // -32768 to 32767, y down
    // On the touchpad. Every new touch has a number of its own, 0 to 127.
    static constexpr int kTouchWidth = 1920, kTouchHeight = 942;   // a DualShock 4's, which we say it is
    struct Finger {
        int number = -1, x = 0, y = 0;   // -1: there is none
        bool operator==(const Finger &) const = default;
    } fingers[2];
    Motion motion;
    bool operator==(const PadState &) const = default;
};

class PadOut {
public:
    using Send = std::function<void(bool state, uint32_t sequence, size_t items, const Bytes &content)>;

    PadOut(bool ps5, Send send) : m_ps5(ps5), m_send(std::move(send)) {}

    void Set(const PadState &p, int64_t ns);
    void Tick(int64_t ns);   // to be called every few milliseconds

    static Bytes State(bool ps5, const PadState &p);
    // What happened between two states, in the order the console wants.
    static std::vector<Bytes> Events(const PadState &from, const PadState &to);

private:
    void SayEvents();
    void SayState(int64_t ns);

    const bool m_ps5;
    const Send m_send;
    std::mutex m_lock;
    PadState m_now, m_said;
    bool m_saidAny = false;
    int64_t m_saidNs = 0, m_newestNs = 0, m_fingersNs = 0;
    uint32_t m_states = 0, m_newest = 0xffffffff;
    std::deque<Bytes> m_recent;   // the newest first
    size_t m_again = 0;
    static const std::vector<int64_t> kAgain;
};
