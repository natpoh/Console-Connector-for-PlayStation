//
// One game: from asking the console for a session to its end. What comes is
// told to the sink, on threads of the session's own.
#pragma once

#include "control.h"
#include "link_test.h"
#include "pad_out.h"

// What is asked of the console.
struct Wish {
    int height = 720, fps = 60, kbps = 0;   // kbps 0: what suits the height
    int Width() const { return height * 16 / 9; }
    int Kbps() const { return kbps ? kbps : height >= 1080 ? 15000 : height >= 720 ? 10000 : height >= 540 ? 6000 : 2000; }
};

// Where a session's threads wait for each other, and where its end is decided.
class Gate {
public:
    struct Over {};

    // The first word stands. Nothing: it was asked for. `by`: who ended it and how, for the log.
    void End(std::optional<Trouble> why, const std::string &by);
    void Change(const std::function<void()> &f);
    void Check() const { if (over) throw Over(); }
    void Hold();
    // Until `ready` is true.
    void Await(int64_t ms, const char *hint, const std::function<bool()> &ready);
    void Pause(int64_t ms);

    Flag over{false};
    std::optional<Trouble> why;
    std::string by;
    int64_t endedNs = 0;

private:
    std::mutex m_lock;
    std::condition_variable m_change;
};

struct GameSink {
    std::function<void(bool wrong)> passcode;
    // Which console it is: 0 a PS4, 1 a PS4 Pro, 2 a PS5; -1 where it did not say. Before `connected`.
    std::function<void(int kind)> console;
    std::function<void()> connected;
    // The console says that it is in use; it is asked again for so long.
    std::function<void(int seconds)> busy;
    std::function<void(int rate, int channels, int samples)> soundFormat;
    std::function<void(const Bytes &packet)> sound;   // one Opus packet; a single byte where the real one was lost
    // `sets`: the parameter sets, start codes in them; with every picture that stands on its own.
    std::function<void(bool key, const Bytes &sets, Bytes picture)> video;
    std::function<void(uint32_t pictures)> lost;
    std::function<void(size_t bytes)> came;           // a whole picture, whether it can be shown or not
    std::function<void(int left, int right)> rumble;
    // For the log: no numbers, keys or ids in it, ever.
    std::function<void(const std::string &)> note;
};

class Stream;

class Session {
public:
    Session(Paired console, std::string host, const Dialect &d, const Wish &wish, GameSink sink);
    ~Session();

    struct Ending {
        std::optional<Trouble> trouble;   // what the person should know, if anything
        std::string by;                   // who ended it and how
    };
    // Holds until the game is over, and everything towards the console is closed.
    Ending Run();

    // From any thread:
    void Stop(const std::string &by) { m_gate.End(std::nullopt, by); }
    bool Rest();                              // the console to rest mode; false: it could not be told
    void Fail(const Trouble &t) { m_gate.End(t, t.what()); }
    bool Passcode(const std::string &digits); // false: nobody asked for it
    void Pad(const PadState &p);
    void WantKeyPicture();

private:
    void Play();
    void Enter();
    void Close();
    std::shared_ptr<Stream> Now();
    std::shared_ptr<Control> Line();

    const Paired m_console;
    const std::string m_host;
    const Dialect &m_first;
    Wish m_wish;
    const GameSink m_sink;
    Gate m_gate;
    std::string m_id;
    std::optional<Leave> m_leave;
    std::optional<PortCipher> m_cipher;
    int64_t m_enteredNs = 0;
    Flag m_passcodeAsked{false};
    std::mutex m_lock;   // of the two:
    std::shared_ptr<Control> m_control;
    std::shared_ptr<Stream> m_stream;
};
