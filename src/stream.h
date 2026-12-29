//
// Pictures, sound and rumble from the console, the pad to it. PROTOCOL.md, 8 to 12.
#pragma once

#include "pictures.h"
#include "session.h"
#include "sounds.h"

class Stream {
public:
    static constexpr int kPort = 9296;

    Stream(const std::string &host, const Dialect &d, std::string id, const PortCipher &cipher, const Link &link, const Wish &wish,
           const GameSink &sink, Gate &gate);
    ~Stream() { Close(); }

    void Open();
    void Pad(const PadState &p) { m_pad.Set(p, NowNs()); }
    void WantKeyPicture();
    // Tells the console that the game is over, and waits a little for its word that it heard. Gives how that went.
    std::string Goodbye();
    // What was last heard on it, and how long ago; for the log.
    std::string Last(int64_t now) const;
    void Close();

    // What the console is told of the game wanted. PROTOCOL.md, 8.
    static std::string LaunchText(const Dialect &d, const Wish &w, const Link &link, const Bytes &own);
    static Bytes SoundHeader(int channels, int rate, int samples);

private:
    struct Size {
        int width, height;
        Bytes sets;
    };
    // Datagrams of one kind that came since the last report, and those that did not.
    class Count {
    public:
        void One(uint32_t number);
        void Take(uint32_t &came, uint32_t &lost);

    private:
        Unwrap16 m_numbers;
        int64_t m_highest = -1, m_reported = -1;
        int m_here = 0;
    };
    struct Task {
        int64_t everyNs, nextNs;
        std::function<void()> f;
    };

    void Every(int64_t ms, std::function<void()> f);
    void Clock();
    void Describe(const ReadFields &m);
    void Message(int kind, const Bytes &m);
    void Media(uint8_t *d, size_t length, uint64_t position);
    void Picture(Bytes data, int size);
    void Lost(uint32_t first, uint32_t last);
    void AskForKeyPicture(int64_t notWithinNs = kSecond);
    void Report();
    void Watch();

    const Dialect &m_d;
    const std::string m_id;
    const PortCipher m_cipher;
    const Link m_link;
    const Wish m_wish;
    const GameSink &m_sink;
    Gate &m_gate;

    std::optional<ReadFields> m_answer, m_description;
    std::atomic<int64_t> m_pictureNs{0}, m_soundNs{0}, m_goodbyeNs{0};   // when each last came
    std::atomic<int> m_message{-1};                                      // the last message's type
    std::atomic<uint32_t> m_here{0};                                     // whole pictures
    Flag m_leaving{false};                                               // nothing more of the player's goes out
    bool m_deaf = false;                                                 // the clock's: a message waits long to be confirmed
    int64_t m_stalledNs = 0;                                             // the clock's: since when no picture comes
    std::vector<Size> m_sizes;
    std::atomic<bool> m_needKey{true};
    std::atomic<int64_t> m_askedNs{0};
    std::mutex m_picturing;
    Pictures m_pictures;
    Sounds m_sounds;
    std::mutex m_counting;
    Count m_pictureCount, m_soundCount;

    std::mutex m_ticking;
    std::condition_variable m_tick;
    std::vector<Task> m_tasks;
    bool m_closed = false;
    Flag m_open{false};

    Talk m_talk;
    PadOut m_pad;
    std::thread m_clock;
};
