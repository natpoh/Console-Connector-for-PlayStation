#include "pictures.h"

#include "repair.h"

namespace {
constexpr int64_t kHoldNs = 16 * kMs;
constexpr size_t kMostOpen = 32;
} // namespace

void Pictures::Unit(const uint8_t *d, size_t at, size_t length, int64_t now) {
    const uint32_t fields = Get32(d + 5);
    const size_t index = fields >> 21, total = (fields >> 10 & 0x7ff) + 1, repair = fields & 0x3ff;
    if (repair >= total || index >= total || length < 2)
        return;
    const int64_t n = m_numbers.Of(Get16(d + 3));
    if (m_next < 0)
        m_next = n;
    if (n < m_next)
        return;
    auto it = m_open.find(n);
    if (it == m_open.end()) {
        it = m_open.emplace(n, Frame{total - repair, total, d[20] >> 5, now}).first;
        it->second.units.resize(total);
    }
    Frame &f = it->second;
    if (f.own != total - repair || f.total != total || f.whole || !f.units[index].empty())
        return;
    f.units[index].assign(d + at, d + at + length);
    f.came++;
    if (!f.broken && f.came >= f.own)
        Join(f);
    Flow(now);
}

void Pictures::Join(Frame &f) {
    bool all = true;
    for (size_t i = 0; i < f.own; i++)
        all = all && !f.units[i].empty();
    if (!all) {
        size_t length = 0;
        for (size_t i = f.own; i < f.total && !length; i++)
            length = f.units[i].size();
        std::vector<Bytes> filled = f.units;
        for (Bytes &u : filled) {
            if (u.size() > length) {
                f.broken = true;
                return;
            }
            if (!u.empty())
                u.resize(length);
        }
        if (!Repair::Mend(filled, f.own)) {
            f.broken = true;
            return;
        }
        for (size_t i = 0; i < f.own; i++) {
            if (!f.units[i].empty())
                continue;
            Bytes &u = filled[i];
            const size_t shorter = Get16(u.data());
            if (length < 2 || shorter + 2 > length) {
                f.broken = true;
                return;
            }
            u.resize(length - shorter);
            f.units[i] = std::move(u);
        }
        m_mended++;
    }
    for (size_t i = 0; i < f.own; i++)
        f.data.insert(f.data.end(), f.units[i].begin() + 2, f.units[i].end());
    f.whole = true;
    f.units.clear();
}

void Pictures::Flow(int64_t now) {
    while (!m_open.empty()) {
        const auto here = m_open.find(m_next);
        if (here != m_open.end() && here->second.whole) {
            Tell(m_next);
            Bytes data = std::move(here->second.data);
            const int size = here->second.size;
            m_open.erase(here);
            m_next++;
            m_sink.picture(std::move(data), size);
            continue;
        }
        const auto later = m_open.upper_bound(m_next);
        if (later == m_open.end() || (now - later->second.since < kHoldNs && m_open.size() < kMostOpen))
            return;
        if (m_badFrom < 0)
            m_badFrom = m_next;
        const int64_t next = later->first;
        const bool whole = later->second.whole;
        m_open.erase(m_next);
        m_next = next;
        if (!whole)
            Tell(m_next);
    }
}

// Pictures from m_badFrom up to `upTo`, that one not included, are lost.
void Pictures::Tell(int64_t upTo) {
    if (m_badFrom < 0)
        return;
    const uint32_t first = m_badFrom & 0xffff, last = (upTo - 1) & 0xffff;
    m_badFrom = -1;
    m_sink.lost(first, last);
}

bool IsKeyPicture(const Bytes &b) {
    for (size_t i = 0; i + 3 < b.size(); i++) {
        if (b[i] || b[i + 1] || b[i + 2] != 1)
            continue;
        const int type = b[i + 3] & 0x1f;
        if (type == 5)
            return true;
        if (type == 1)
            return false;
        i += 2;
    }
    return false;
}
