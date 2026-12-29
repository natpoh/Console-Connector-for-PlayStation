//
// What the bridge reads of this PC's own gamepads, without any console:
//   bridge-checks pads [seconds]
// Every change is told; while cross is pressed the pad shakes.
#include "pad_in.h"

#include <timeapi.h>

#include <cstdio>

#pragma comment(lib, "winmm.lib")

int Pads(int seconds) {
    static const char *const names[] = {"up", "down", "left", "right", "cross", "circle", "square", "triangle",
                                        "L1", "R1", "L3", "R3", "options", "share", "PS", "touchpad"};
    std::atomic<bool> cross{false};
    std::string before;
    int64_t held = 0;
    PadIn::Sink sink;
    sink.playing = [](const char *name) { std::printf("%s\n", name ? name : "no gamepad"); };
    sink.note = [](const std::string &s) { std::printf("%s\n", s.c_str()); };
    sink.state = [&](const PadState &p) {
        std::string s;
        for (int i = 0; i < 16; i++)
            if (p.buttons >> i & 1)
                s += std::string(" ") + names[i];
        const auto number = [&](const char *what, int v) { if (v) s += std::string(" ") + what + " " + std::to_string(v); };
        number("L2", p.l2 / 16);
        number("R2", p.r2 / 16);
        number("left x", p.lx / 4096);
        number("left y", p.ly / 4096);
        number("right x", p.rx / 4096);
        number("right y", p.ry / 4096);
        for (const PadState::Finger &f : p.fingers)
            if (f.number >= 0)
                s += " finger " + std::to_string(f.number) + " at " + std::to_string(f.x / 100) + " " + std::to_string(f.y / 100);
        if (s != before)
            std::printf("  %s\n", s.empty() ? "-" : s.c_str() + 1);
        before = s;
        if (NowNs() - held > 2 * kSecond && !(p.motion == Motion())) {
            const Motion &m = p.motion;
            std::printf("  turning %.2f %.2f %.2f, pull %.2f %.2f %.2f, held %.2f %.2f %.2f %.2f\n", m.turning[0], m.turning[1], m.turning[2],
                        m.acceleration[0], m.acceleration[1], m.acceleration[2], m.orientation[0], m.orientation[1], m.orientation[2], m.orientation[3]);
            held = NowNs();
        }
        cross = p.buttons >> PadState::kCross & 1;
    };
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    timeBeginPeriod(1);
    PadIn in(sink, PadIn::Source());
    for (int i = 0; i < seconds * 50; i++, Sleep(20))
        in.Rumble(cross ? 160 : 0, cross ? 160 : 0);
    return 0;
}
