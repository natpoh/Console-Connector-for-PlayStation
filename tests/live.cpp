//
// Pairs with the stand-in console (tools/console_double.py) and plays a game with it, on this PC:
//   bridge-checks live <seconds> <file>
// The pictures and the sound's packets go to the file, for tools/compare.py; the decoded
// sound to <file>.pcm.
#include "discovery.h"
#include "session.h"

#include <opus.h>

#include <atomic>
#include <cstdio>

int Live(int count, char **words) {
    if (count < 2)
        return 2;
    const int seconds = std::atoi(words[0]);
    const std::string host = "127.0.0.1";
    const auto a = Discovery::AskOne(host, 3000, kNever);
    if (!a)
        return std::printf("nobody there\n"), 1;
    FILE *file = nullptr, *pcm = nullptr;
    fopen_s(&file, words[1], "wb");
    fopen_s(&pcm, (std::string(words[1]) + ".pcm").c_str(), "wb");
    std::mutex lock;
    const auto keep = [&](int kind, const Bytes &b) {
        Bytes head = {static_cast<uint8_t>(kind)};
        Add32(head, static_cast<uint32_t>(b.size()));
        std::lock_guard<std::mutex> hold(lock);
        std::fwrite(head.data(), 1, head.size(), file);
        std::fwrite(b.data(), 1, b.size(), file);
    };
    try {
        const Dialect &d = Dialect::Of(a->Ps5(), a->System());
        const Paired p = Pairing::Pair(host, 12345678, {1, 2, 3, 4, 5, 6, 7, 8}, d);
        const int64_t start = NowNs();
        const auto say = [&](const std::string &s) { std::printf("%6.2f  %s\n", static_cast<double>(NowNs() - start) / kSecond, s.c_str()); };
        std::atomic<int> pictures{0}, sounds{0};
        std::atomic<int64_t> pressed{0};
        bool sets = false;
        OpusDecoder *opus = nullptr;
        GameSink sink;
        sink.passcode = [&](bool) { say("a passcode is asked for"); };
        sink.console = [&](int kind) { say("a console of kind " + std::to_string(kind)); };
        sink.came = [](size_t) {};
        sink.connected = [&] { say("connected"); };
        sink.busy = [&](int seconds) { say("in use, asked again for " + std::to_string(seconds) + " s"); };
        sink.soundFormat = [&](int rate, int channels, int samples) {
            say("sound " + std::to_string(rate) + " " + std::to_string(channels) + " " + std::to_string(samples));
            opus = opus_decoder_create(rate, channels, nullptr);
        };
        sink.sound = [&](const Bytes &b) {
            sounds++;
            keep(3, b);
            opus_int16 out[5760 * 2];
            const int n = opus_decode(opus, b.data(), static_cast<int>(b.size()), out, 5760, 0);
            std::fwrite(out, 4, std::max(n, 0), pcm);
        };
        sink.video = [&](bool key, const Bytes &s, Bytes picture) {
            if (!sets)
                keep(1, s);
            sets = true;
            if (pictures++ == 0)
                say(std::string("first picture, key: ") + (key ? "true" : "false"));
            keep(2, picture);
        };
        sink.lost = [&](uint32_t n) { say("lost " + std::to_string(n)); };
        sink.rumble = [&](int left, int right) {
            say("rumble " + std::to_string(left) + " " + std::to_string(right) + ", " +
                std::to_string(static_cast<double>(NowNs() - pressed) / kMs) + " ms after the button");
        };
        sink.note = [&](const std::string &s) { say("note: " + s); };
        Session game(p, host, d, Wish(), sink);
        std::thread player([&] {
            Sleep(seconds * 500);
            PadState s;
            s.buttons = 1u << PadState::kCross;
            s.lx = 1000;
            s.ly = -1000;
            pressed = NowNs();
            game.Pad(s);
            Sleep(300);
            s = PadState();
            s.l2 = 120;
            pressed = NowNs();
            game.Pad(s);
            Sleep(300);
            game.Pad(PadState());
            Sleep(seconds * 500);
            game.Stop("we were told to quit");
        });
        const auto [t, by] = game.Run();
        say(t ? "ended: " + std::string(t->what()) + ". " + t->hint : "ended, as asked");
        player.join();
        say(std::to_string(pictures) + " pictures, " + std::to_string(sounds) + " sound packets");
    } catch (const Trouble &t) {
        std::printf("trouble: %s. %s\n", t.what(), t.hint.c_str());
    }
    std::fclose(file);
    std::fclose(pcm);
    return 0;
}
