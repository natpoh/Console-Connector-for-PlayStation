//
// One UDP conversation with the console: messages that arrive, all and in their
// order, and next to them datagrams that may be lost. PROTOCOL.md, 7.
#pragma once

#include "fields.h"
#include "net.h"
#include "stream_keys.h"

#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

// Unwraps a number of 16 bits to the nearest one that goes on from the last.
class Unwrap16 {
public:
    int64_t Of(uint32_t n) {
        if (m_last < 0)
            return m_last = static_cast<int64_t>(n) + (1 << 16);
        const int64_t v = m_last + static_cast<int16_t>(n - static_cast<uint32_t>(m_last));
        if (v > m_last)
            m_last = v;
        return v;
    }

private:
    int64_t m_last = -1;
};

// The sink is called on the thread that listens. Sending is for any thread.
class Talk {
public:
    enum Kind { kMessage = 0, kRumble = 7 };
    struct Sink {
        // A whole one; `kind` says whether it is a message, a rumble or another.
        std::function<void(int kind, const Bytes &m)> message;
        // A picture's or a sound's, its check value right. `position`: negative before there are keys.
        std::function<void(uint8_t *d, size_t length, int64_t position)> media;
        std::function<void(const std::string &why)> gone;
    };

    Talk(const std::string &host, int port, Sink sink, const Flag &stop);
    ~Talk() { Close(); }

    void Open();
    // From now on everything is checked, and what came too early is looked at.
    void Keys(std::unique_ptr<WayKeys> toConsole, std::unique_ptr<WayKeys> fromConsole);

    // Returns the number of its last piece, for Confirmed.
    uint32_t Send(int channel, const Fields &m);
    bool Confirmed(uint32_t sent);
    void Report(uint32_t received, uint32_t lost);
    // The pad: a head of 12 bytes and hidden content.
    void Pad(bool state, uint32_t sequence, size_t items, const Bytes &content);
    void Raw(const Bytes &m) { Put(m); }   // as it is, for the link test
    // To be called every few tens of milliseconds: repeats what was not confirmed.
    void Tick();
    void Close();

    int64_t HeardNs() const { return m_heardNs; }   // when the console was last heard
    uint32_t Wrong() const { return m_wrong; }      // datagrams whose check value was not right
    uint32_t Refusals() const { return m_refusals; } // how often the network said that nobody listens there
    int64_t UnconfirmedNs();                        // for how long the oldest message waits to be confirmed
    void Largest(size_t bytes) { m_largest = bytes; }
    // The listening thread's own, for what the sink is given.
    WayKeys &FromConsole() { return *m_fromConsole; }

private:
    struct Sent {
        uint32_t number;
        Bytes m;
        int64_t first, last;
    };
    struct Piece {
        uint8_t flags;
        Bytes content;
    };

    Bytes Shake(int type, const Bytes &content, int wanted, size_t least);
    Bytes Chunk(int type, int flags, const Bytes &content) const;
    bool Fits(const uint8_t *d, size_t length) const;
    void Seal(Bytes &m, size_t checkAt, size_t positionAt);
    void Put(const Bytes &m);
    void Listen();
    void Take(uint8_t *d, size_t length);
    int64_t Right(uint8_t *d, size_t length, size_t checkAt, size_t positionAt, bool hidePosition);
    void Confirm();
    void Data(const uint8_t *d, size_t length);
    void Whole(Piece &p);

    Udp m_socket;
    const Sink m_sink;
    const Flag &m_stop;
    Flag m_closed{false};
    std::thread m_listener;
    const uint32_t m_own;
    uint32_t m_other = 0;
    std::atomic<int64_t> m_heardNs;
    std::atomic<uint32_t> m_wrong{0}, m_refusals{0};
    std::atomic<size_t> m_largest{1404};

    // Everything that goes out goes through here, one at a time: positions must never be used twice.
    std::mutex m_out;
    uint32_t m_number;
    uint64_t m_position = 0;
    std::unique_ptr<WayKeys> m_toConsole;
    std::deque<Sent> m_waiting;

    std::mutex m_into;
    std::unique_ptr<WayKeys> m_fromConsole;
    Positions m_positions;
    std::vector<Bytes> m_early;
    uint32_t m_expected = 0, m_origin = 0;
    std::map<uint32_t, Piece> m_ahead;   // by how far they are from the first, which does not wrap
    Bytes m_building;
};
