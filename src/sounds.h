//
// Sorts the sound's packets, takes the lost ones from the copies in the
// datagrams after them, and says where one never came. PROTOCOL.md, 10.
#pragma once

#include "talk.h"

#include <algorithm>

class Sounds {
public:
    // One Opus packet; one of a single byte where the real one was lost.
    explicit Sounds(std::function<void(const Bytes &)> out) : m_out(std::move(out)) {}

    // `d`: a sound's datagram with its content, from `at` on, in the clear.
    void Units(const uint8_t *d, size_t at, size_t length) {
        const size_t size = d[7];
        const int copies = d[8] >> 4, fresh = d[8] & 15;
        if (size == 0 || fresh == 0 || length < size * (fresh + copies))
            return;
        const int64_t n = m_numbers.Of(Get16(d + 3));
        if (m_next < 0)
            m_next = n;
        const auto take = [&](int64_t frame, int unit) {
            if (frame >= m_next && !m_kept.count(frame))
                m_kept[frame] = Bytes(d + at + unit * size, d + at + (unit + 1) * size);
        };
        for (int i = 0; i < fresh; i++)
            take(n + i, i);
        for (int i = 0; i < copies; i++)
            take(n - copies + i, fresh + i);
        while (!m_kept.empty()) {
            const auto it = m_kept.find(m_next);
            if (it != m_kept.end()) {
                m_first = it->second[0];
                const Bytes p = std::move(it->second);
                m_kept.erase(it);
                m_next++;
                m_out(p);
                continue;
            }
            if (m_kept.begin()->first - m_next > 50) {   // (half a second: a new start)
                m_next = m_kept.begin()->first;
                continue;
            }
            if (m_next >= n - std::max(copies, kLate))
                break;
            // It will not come. A packet of its first byte alone, for the same length with no
            // data in it (RFC 6716, 3.1 and 3.2.1), has Opus make up what is missing.
            m_next++;
            if (m_first >= 0)
                m_out({static_cast<uint8_t>(m_first & 0xfc)});
        }
    }

private:
    static constexpr int kLate = 2;   // how far the order may be out where there are no copies

    const std::function<void(const Bytes &)> m_out;
    Unwrap16 m_numbers;
    std::map<int64_t, Bytes> m_kept;
    int64_t m_next = -1;
    int m_first = -1;
};
