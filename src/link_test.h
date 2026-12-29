//
// Measures the way before the stream is opened: the round trip, and how large a
// datagram passes. PROTOCOL.md, 7.
#pragma once

#include "talk.h"

#include <condition_variable>

// The sizes are those of whole IP packets.
struct Link {
    static constexpr int kMost = 1454, kLeast = 576;
    int toUs = kMost, fromUs = kMost;
    int64_t rttUs = 1000;
};

class LinkTest {
public:
    LinkTest(const std::string &host, const Flag &stop);
    // Holds until it is done; throws Broken where it could not be, or was stopped.
    Link Run();

private:
    struct Arrived {
        Bytes d;
        int64_t ns;
    };
    using IsRight = std::function<bool(const Bytes &)>;

    int64_t Answered(int64_t waitMs, const IsRight &right);          // when it came, or -1
    int64_t Probe(int n, int bytes, int64_t waitMs);                 // the time it took, ns, or -1
    void WaitFor(int64_t ms, const std::function<bool(const ReadFields &)> &right);
    void Arrive(uint32_t sent);
    int Largest(const std::function<bool(int size)> &passes);
    void Look();                                                     // throws where it is over

    const Flag &m_stop;
    std::mutex m_lock;
    std::condition_variable m_change;
    std::deque<Arrived> m_media;
    std::deque<ReadFields> m_messages;
    std::string m_gone;
    Talk m_talk;   // the last: its thread uses the others
};

Fields Goodbye(const std::string &why);
