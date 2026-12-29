#include "commands.h"
#include "discovery.h"
#include "json_out.h"
#include "log.h"
#include "pad_in.h"
#include "session.h"

#include "audio_out.h"
#include "video_out.h"
#ifdef BRIDGE_THIS_PC_ONLY
#include "../tests/made_up_pads.h"
#endif

#include <opus.h>
#include <timeapi.h>

#include <algorithm>
#include <cstdio>

#pragma comment(lib, "winmm.lib")

namespace {

constexpr int64_t kWakeNs = 45 * kSecond;
constexpr int64_t kNoPictureNs = 30 * kSecond;
constexpr size_t kMostWaiting = 30;   // pictures: half a second

// What the person wants of the running command, from stdin's thread. It is never
// taken away: that thread may outlive the command.
class Wanted {
public:
    Flag stop{false};

    void Game(std::shared_ptr<Session> s) {
        std::lock_guard<std::mutex> hold(m_lock);
        m_game = std::move(s);
    }
    void Quit(bool rest, const char *by) {
        Log(by);
        const auto g = Now();
        stop = true;
        if (!g)
            return;
        if (rest && g->Rest())
            JsonLine("resting").Send();
        g->Stop(by);
    }
    void Line(const std::string &line) {
        if (line == "quit")
            Quit(false, "we were told to quit");
        else if (line == "rest")
            Quit(true, "we were told to put the console to rest and quit");
        else if (line.rfind("pin ", 0) == 0) {
            const std::string digits = Trim(line.substr(4));
            const auto g = Now();
            if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos)
                Log("a passcode that is not one");
            else if (!g || !g->Passcode(digits))
                Log("a passcode nobody asked for");
        } else if (!line.empty()) {
            Log("a line on stdin that is no command");   // (not repeated: it may be a passcode)
        }
    }
    void Listen() {
        const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (!in || in == INVALID_HANDLE_VALUE)
            return;   // (there was none from the start: nothing can close)
        std::string line;
        char c[256];
        DWORD n = 0;
        while (ReadFile(in, c, sizeof(c), &n, nullptr) && n > 0)
            for (DWORD i = 0; i < n; i++) {
                if (c[i] != '\n') {
                    line += c[i];
                    continue;
                }
                Line(Trim(line));
                line.clear();
            }
        Quit(false, "stdin was closed: whoever started us is gone");
    }

private:
    std::shared_ptr<Session> Now() {
        std::lock_guard<std::mutex> hold(m_lock);
        return m_game;
    }
    std::mutex m_lock;
    std::shared_ptr<Session> m_game;
};

// One game's picture and sound.
class Player {
public:
    Player(VideoOut &video, bool sound, FILE *dump) : m_video(video), m_wantSound(sound), m_dump(dump) {}
    ~Player() { End(); }

    void Begin(std::shared_ptr<Session> game, int64_t forMs, bool verbose) {
        m_game = std::move(game);
        m_forMs = forMs;
        m_verbose = verbose;
        m_showing = std::thread([this] { Show(); });
        m_ticking = std::thread([this] { Tick(); });
    }

    void End() {
        {
            std::lock_guard<std::mutex> hold(m_lock);
            m_over = true;
        }
        m_change.notify_all();
        for (std::thread *t : {&m_showing, &m_ticking})
            if (t->joinable())
                t->join();
        m_sound.Close();
        if (m_opus)
            opus_decoder_destroy(m_opus);
        m_opus = nullptr;
    }

    // ── what the session tells ──

    void SoundFormat(int rate, int channels) {
        if (!m_wantSound)
            return;
        std::string why;
        int error = OPUS_OK;
        m_opus = opus_decoder_create(rate, channels, &error);
        if (error != OPUS_OK)
            why = "The console's sound is of a kind that cannot be played.";
        else
            m_sound.Open(channels, rate, &why);
        if (!why.empty()) {
            if (m_opus)
                opus_decoder_destroy(m_opus);
            m_opus = nullptr;
            JsonLine("audio").Add("ok", false).Add("message", why).Send();
        } else {
            JsonLine("audio").Add("ok", true).Add("channels", channels).Add("rate", rate).Send();
        }
    }

    void Sound(const Bytes &packet) {
        if (!m_opus)
            return;
        // (of a packet of one byte Opus makes up what is missing)
        const int n = opus_decode(m_opus, packet.data(), static_cast<int>(packet.size()), m_pcm.data(), kLongestPacket, 0);
        if (n > 0)
            m_sound.Write(m_pcm.data(), n);
    }

    void Picture(bool key, const Bytes &sets, Bytes picture) {
        std::lock_guard<std::mutex> hold(m_lock);
        if (m_waiting.size() >= kMostWaiting) {
            Log("the pictures cannot be decoded in time");
            m_waiting.clear();
            m_onlyKey = true;
        }
        if (m_onlyKey && !key)
            return;
        m_onlyKey = false;
        if (key)
            picture.insert(picture.begin(), sets.begin(), sets.end());
        m_waiting.push_back(std::move(picture));
        m_change.notify_all();
    }

    void Lost(uint32_t pictures) { m_lost += pictures; }
    void Came(size_t bytes) { m_bytes += bytes; }

    // The person is asked for the passcode: that is not the console being slow.
    void Asked() { m_since = 0; }
    void Connected() { m_since = NowNs(); }

    uint64_t Shown() const { return m_shown; }
    bool NoPicture() const { return m_noPicture; }

private:
    void Show() {
        std::unique_lock<std::mutex> hold(m_lock);
        for (;;) {
            m_change.wait(hold, [this] { return m_over || !m_waiting.empty(); });
            if (m_over)
                return;
            const Bytes picture = std::move(m_waiting.front());
            m_waiting.pop_front();
            hold.unlock();
            if (m_dump)
                std::fwrite(picture.data(), 1, picture.size(), m_dump);
            const bool ok = m_video.Push(picture.data(), picture.size(), static_cast<int32_t>(m_lost.exchange(0)));
            if (m_shown == 0 && m_video.Published() > 0) {
                JsonLine("streaming").Add("width", m_video.Width()).Add("height", m_video.Height())
                    .Add("first_picture_s", static_cast<double>(NowNs() - m_begun) / kSecond).Send();
                m_firstNs = NowNs();
                Log("the first picture is shown");
            }
            m_shown = m_video.Published();
            m_width = m_video.Width();
            m_height = m_video.Height();
            hold.lock();
            if (!ok) {
                Log("the decoder refused a picture");
                m_waiting.clear();
                m_onlyKey = true;
            }
            if (m_onlyKey) {
                hold.unlock();
                m_game->WantKeyPicture();
                hold.lock();
            }
        }
    }

    void Tick() {
        uint64_t before = 0, bytes = 0;
        int64_t said = 0;
        std::unique_lock<std::mutex> hold(m_lock);
        while (!m_change.wait_for(hold, std::chrono::milliseconds(50), [this] { return m_over; })) {
            const int64_t now = NowNs(), first = m_firstNs, since = m_since;
            if (first == 0) {
                if (since && now - since > kNoPictureNs) {
                    m_since = 0;
                    m_noPicture = true;
                    m_game->Fail(Trouble("No picture came from the console", "Try again, and restart the console if it happens again"));
                }
                continue;
            }
            if (said == 0) {
                said = first;
                before = m_shown;
                bytes = m_bytes;
            }
            if (now - said >= kSecond) {
                const uint64_t shown = m_shown, came = m_bytes;
                const double seconds = static_cast<double>(now - said) / kSecond;
                JsonLine("stats").Add("fps", static_cast<double>(shown - before) / seconds)
                    .Add("kbps", static_cast<int>(static_cast<double>(came - bytes) * 8 / 1000 / seconds))
                    .Add("width", m_width.load()).Add("height", m_height.load()).Send();
                if (m_verbose)
                    Log(std::to_string(shown) + " pictures, " + std::to_string(m_waiting.size()) + " waiting");
                said = now;
                before = shown;
                bytes = came;
            }
            if (m_forMs && now - first >= m_forMs * kMs) {
                m_forMs = 0;
                hold.unlock();
                m_game->Stop("the time given with --seconds is over");
                hold.lock();
            }
        }
    }

    VideoOut &m_video;
    const bool m_wantSound;
    FILE *const m_dump;
    std::shared_ptr<Session> m_game;
    int64_t m_forMs = 0;
    bool m_verbose = false;

    AudioOut m_sound;
    OpusDecoder *m_opus = nullptr;
    static constexpr int kLongestPacket = 5760;   // samples: 120 ms, as long as Opus has them
    std::vector<opus_int16> m_pcm = std::vector<opus_int16>(kLongestPacket * 2);

    std::mutex m_lock;
    std::condition_variable m_change;
    std::deque<Bytes> m_waiting;
    bool m_onlyKey = false, m_over = false;
    std::atomic<uint32_t> m_lost{0};
    std::atomic<uint64_t> m_shown{0}, m_bytes{0};
    std::atomic<int> m_width{0}, m_height{0};
    const int64_t m_begun = NowNs();
    std::atomic<int64_t> m_since{NowNs()}, m_firstNs{0};
    Flag m_noPicture{false};
    std::thread m_showing, m_ticking;
};

// Until the console is on; nothing where it did not wake, or the person stopped.
std::optional<Discovery::Answer> WakeUp(const Paired &p, const std::string &host, const Flag &stop) {
    const int64_t end = NowNs() + kWakeNs;
    int64_t sent = 0;
    while (NowNs() < end && !stop) {
        if (NowNs() - sent > 2 * kSecond) {
            Discovery::SendWake(host, p.registKey, p.Ps5());
            sent = NowNs();
        }
        const auto a = Discovery::AskOne(host, 1000, stop);
        if (a && a->On())
            return a;
        for (int i = 0; i < 10 && a && !stop; i++)
            Sleep(50);
    }
    return std::nullopt;
}

} // namespace

int StreamCommand(const Options &o) {
    Wish wish;
    wish.height = o.Number("height", 720, 360, 1080);
    wish.fps = o.Number("fps", 60, 30, 60);
    // (0 is "as the console likes"; what is out of reach is no reason not to play)
    wish.kbps = o.Number("bitrate", 0, 0, 10'000'000);
    if (wish.kbps)
        wish.kbps = std::clamp(wish.kbps, 500, 50'000);
    if (wish.height != 360 && wish.height != 540 && wish.height != 720 && wish.height != 1080)
        throw Trouble("The option --height takes 360, 540, 720 or 1080");
    if (wish.fps != 30 && wish.fps != 60)
        throw Trouble("The option --fps takes 30 or 60");
    const int64_t forMs = o.Seconds("seconds", 0, 1'000'000);
    const std::string adapter = o.Text("adapter");
    char *rest = nullptr;
    const uint64_t luid = std::strtoull(adapter.c_str(), &rest, 16);
    if (*rest)
        throw Trouble("The option --adapter takes a number in hex");

    Store store(o.NeededPath("store"));
    const Paired p = store.Find(o.Text("name"));
    const std::string host = o.Text("host").empty() ? p.host : o.Text("host");

    FILE *dump = nullptr;
    if (!o.Wide("dump").empty() && _wfopen_s(&dump, o.NeededPath("dump").c_str(), L"wb") != 0)
        throw Trouble("The file for --dump cannot be written");

    timeBeginPeriod(1);
    VideoOut video;
    std::string why;
    if (!video.Init(luid, o.Text("share"), &why))
        throw Trouble(why);

    static Wanted &wanted = *new Wanted;
    std::thread([] { wanted.Listen(); }).detach();

    const int64_t begun = NowNs();
    Log("begun: " + std::to_string(wish.height) + "p at " + std::to_string(wish.fps));
    const auto ended = [&](const char *reason, const std::string &detail, const std::string &hint, uint64_t pictures) {
        video.Shutdown();
        Log(std::string("ended: ") + reason + (detail.empty() ? "" : " (" + detail + ")") + "; " + std::to_string(pictures) +
            " pictures shown, " + Span(NowNs() - begun) + " in all");
        if (dump)
            std::fclose(dump);
        JsonLine("ended").Add("reason", reason).Add("detail", detail).Add("hint", hint).Add("pictures", pictures).Send();
        return hint.empty() ? 0 : 1;
    };
    const auto stopped = [&](uint64_t pictures) { return ended("Stopped", "", "", pictures); };

    // Is it there, and on?
    std::optional<Discovery::Answer> a = Discovery::AskOne(host, 3000, wanted.stop);
    if (!wanted.stop && o.Has("wake") && !(a && a->On())) {
        JsonLine("waking").Add("host", host).Send();
        Log("waking the console");
        a = WakeUp(p, host, wanted.stop);
        if (!a && !wanted.stop) {
            const Trouble t("The console did not wake", "Allow it in its Power Save Settings, or turn it on yourself");
            return ended(t.what(), "", Sentences(t), 0);
        }
    }
    if (wanted.stop)
        return stopped(0);
    if (!a || a->Resting()) {
        const Trouble t = a ? Trouble("The console is in rest mode", "Turn it on, or let FlatVR wake it")
                            : Trouble("The console did not answer", "Is it on, and on the same network?");
        return ended(t.what(), "", Sentences(t), 0);
    }
    const Dialect &d = Dialect::Of(a->Ps5(), a->System());
    Log("the console is on");

    video.SetState(RPB_STATE_CONNECTING);
    JsonLine("connecting").Add("name", p.name).Add("host", host).Add("width", wish.Width()).Add("height", wish.height)
        .Add("fps", wish.fps).Add("decoder", video.OnCard() ? "card" : "processor").Send();

    Player player(video, !o.Has("no-audio"), dump);
    std::unique_ptr<PadIn> pad;
    GameSink sink;
    sink.passcode = [&](bool wrong) {
        player.Asked();
        JsonLine("login_pin_request").Add("incorrect", wrong).Send();
        Log(wrong ? "the passcode was wrong" : "a passcode is asked for");
    };
    static constexpr const char *kModels[] = {"PS4", "PS4 Pro", "PS5"};
    int kind = -1;
    sink.console = [&](int k) { kind = k; };
    sink.connected = [&] {
        player.Connected();
        JsonLine line("connected");
        if (kind >= 0 && kind < 3)
            line.Add("model", kModels[kind]).Add("max_height", kind == 0 ? 720 : 1080);
        line.Send();
        Log(std::string("connected: ") + (kind >= 0 && kind < 3 ? kModels[kind] : "a console of a kind we do not know"));
        if (host != p.host)
            try {
                Paired seen = p;
                seen.host = host;
                store.Keep(seen);
            } catch (const Trouble &) {
                Log("the console's new address was not saved");
            }
    };
    sink.soundFormat = [&](int rate, int channels, int) { player.SoundFormat(rate, channels); };
    sink.sound = [&](const Bytes &packet) { player.Sound(packet); };
    sink.video = [&](bool key, const Bytes &sets, Bytes picture) { player.Picture(key, sets, std::move(picture)); };
    sink.lost = [&](uint32_t pictures) { player.Lost(pictures); };
    sink.came = [&](size_t bytes) { player.Came(bytes); };
    sink.rumble = [&](int left, int right) { if (pad) pad->Rumble(left, right); };
    sink.busy = [&](int seconds) {
        player.Asked();   // (that is not the console being slow either)
        JsonLine("console_busy").Add("seconds", seconds).Send();
    };
    sink.note = Log;
    const auto game = std::make_shared<Session>(p, host, d, wish, sink);
    if (!o.Has("no-pad")) {
        PadIn::Source pads;
#ifdef BRIDGE_THIS_PC_ONLY
        MadeUpPads(&pads);
#endif
        const auto playing = [](const char *name) {
            JsonLine line("gamepad");
            line.Add("connected", name != nullptr);
            if (name)
                line.Add("name", name);
            line.Send();
            Log(name ? std::string("gamepad: ") + name : "no gamepad any more");
        };
        pad = std::make_unique<PadIn>(PadIn::Sink{[&](const PadState &s) { game->Pad(s); }, playing, Log}, pads);
    }
    player.Begin(game, forMs, o.Has("verbose"));
    wanted.Game(game);
    if (wanted.stop)
        game->Stop("we were told to quit before it began");
    const auto [t, by] = game->Run();
    wanted.Game(nullptr);
    pad.reset();
    player.End();
    if (!t)
        return stopped(player.Shown());
    if (player.NoPicture())
        SendError(Sentences(*t));
    return ended(t->what(), by, Sentences(*t), player.Shown());
}
