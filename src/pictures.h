//
// Puts pictures together out of their units, mends those that came with holes,
// and hands them on in their order. A picture that cannot be had is given up
// once a later one has waited for it. PROTOCOL.md, 10 and 11.
#pragma once

#include "talk.h"

class Pictures {
public:
    struct Sink {
        std::function<void(Bytes data, int size)> picture;   // `size`: which of the stream's sizes it has
        // Pictures that will not come; their numbers as the console gave them.
        std::function<void(uint32_t first, uint32_t last)> lost;
    };
    explicit Pictures(Sink sink) : m_sink(std::move(sink)) {}

    // One unit: a picture's datagram `d`, its content, from `at` on, in the clear.
    void Unit(const uint8_t *d, size_t at, size_t length, int64_t now);
    // Hands on what can be; to be called now and then even when nothing comes.
    void Flow(int64_t now);
    int Mended() const { return m_mended; }   // pictures given back out of repair units

private:
    struct Frame {
        size_t own, total;
        int size;
        int64_t since;
        std::vector<Bytes> units;
        size_t came = 0;
        Bytes data;
        bool whole = false;
        bool broken = false;   // it has all it needs and still cannot be read
    };
    void Join(Frame &f);
    void Tell(int64_t upTo);

    const Sink m_sink;
    std::map<int64_t, Frame> m_open;
    Unwrap16 m_numbers;
    int64_t m_next = -1, m_badFrom = -1;
    int m_mended = 0;
};

// Whether a coded picture stands on its own: an IDR picture (H.264, 7.4.1.2.4: type 5).
bool IsKeyPicture(const Bytes &b);
