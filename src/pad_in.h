//
// The PC's gamepads, as the console's own: PlayStation ones by their own reports, all
// others through XInput. The one last touched plays.
#pragma once

#include "hid.h"
#include "pad_out.h"

#include <windows.h>
#include <xinput.h>

#include <atomic>
#include <condition_variable>
#include <set>
#include <thread>

// By position: A is cross, B circle, X square, Y triangle. Back is the touchpad's
// click, Start options, both together the PS button.
class PadMap {
public:
    PadState Of(const XINPUT_GAMEPAD &g);

private:
    bool m_both = false;
};

class PadIn {
public:
    struct Sink {
        std::function<void(const PadState &)> state;     // every few milliseconds
        std::function<void(const char *name)> playing;   // when another one plays than before; nullptr: there is none
        std::function<void(const std::string &)> note;   // for the log
    };
    // Windows' own, or a check's.
    struct Source {
        DWORD (WINAPI *get)(DWORD, XINPUT_STATE *) = XInputGetState;
        DWORD (WINAPI *set)(DWORD, XINPUT_VIBRATION *) = XInputSetState;
        std::function<std::vector<HidFound>()> list = Hid::List;
        std::function<std::unique_ptr<HidDevice>(const HidFound &, bool *held)> open = Hid::Open;
    };
    // One pad that is there.
    struct One {
        explicit One(std::wstring k, const char *n, bool ps) : key(std::move(k)), name(n), playStation(ps) {}
        virtual ~One() = default;
        virtual bool Read(int64_t ns) = 0;             // into `now`; false: it is gone
        virtual bool Shake(int left, int right) = 0;   // false: not now, but later
        const std::wstring key;
        const char *const name;
        const bool playStation;
        PadState now;
        int64_t touched = 0, still = 0;   // when it last was the one, and the other
    };

    PadIn(Sink sink, Source source);
    ~PadIn();
    void Rumble(int left, int right) { m_rumble = left << 8 | right; }   // 0 to 255 each

private:
    void Look();
    void Run();
    One *Choose(One *playing, int64_t ns) const;
    void Arrived(std::unique_ptr<One> p);

    const Sink m_sink;
    const Source m_source;
    std::atomic<int> m_rumble{0};
    std::atomic<bool> m_stop{false};
    std::vector<std::unique_ptr<One>> m_pads;   // the reading thread's

    std::mutex m_lock;   // of the three:
    std::condition_variable m_change;
    std::vector<std::unique_ptr<One>> m_new;
    std::set<std::wstring> m_known;
    std::thread m_looking, m_reading;
};
