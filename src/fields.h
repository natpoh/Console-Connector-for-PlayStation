//
// The little of the Protocol Buffers wire format that the console's messages use.
#pragma once

#include "bytes.h"

class Fields {
public:
    Fields &Put(int field, uint32_t v) { Number(field * 8u); Number(v); return *this; }
    Fields &Put(int field, int v) { return Put(field, static_cast<uint32_t>(v)); }
    Fields &Put(int field, bool v) { return Put(field, v ? 1u : 0u); }
    Fields &Put(int field, const Bytes &v) {
        Number(field * 8u + 2);
        Number(v.size());
        AddAll(m_out, v);
        return *this;
    }
    Fields &Put(int field, const std::string &v) { return Put(field, ToBytes(v)); }
    Fields &Put(int field, const char *v) { return Put(field, std::string(v)); }
    Fields &Put(int field, const Fields &v) { return Put(field, v.m_out); }
    const Bytes &Out() const { return m_out; }

private:
    void Number(uint64_t v) {
        for (; v > 0x7f; v >>= 7)
            Add8(m_out, static_cast<uint32_t>(v & 0x7f) | 0x80);
        Add8(m_out, static_cast<uint32_t>(v));
    }
    Bytes m_out;
};

// What was read: the numbers and the byte strings, in their order.
class ReadFields {
public:
    explicit ReadFields(const Bytes &b) {
        size_t at = 0;
        const auto number = [&] {
            uint64_t v = 0;
            for (int shift = 0; shift < 64; shift += 7) {
                if (at >= b.size())
                    throw Broken("a message that breaks off");
                const uint8_t c = b[at++];
                v |= static_cast<uint64_t>(c & 0x7f) << shift;
                if (!(c & 0x80))
                    return v;
            }
            throw Broken("a number without an end");
        };
        const auto take = [&](uint64_t n) {
            if (n > b.size() - at)
                throw Broken("a message that breaks off");
            at += static_cast<size_t>(n);
            return Bytes(b.begin() + (at - static_cast<size_t>(n)), b.begin() + at);
        };
        while (at < b.size()) {
            const uint64_t tag = number();
            const int field = static_cast<int>(tag >> 3);
            switch (tag & 7) {
            case 0: m_numbers.emplace_back(field, number()); break;
            case 1: take(8); break;
            case 2: m_strings.emplace_back(field, take(number())); break;
            case 5: take(4); break;
            default: throw Broken("a message of a kind we do not know");
            }
        }
    }

    // The last one stands; `none` where there is none.
    int64_t Number(int field, int64_t none = -1) const {
        for (auto it = m_numbers.rbegin(); it != m_numbers.rend(); ++it)
            if (it->first == field)
                return static_cast<int64_t>(it->second);
        return none;
    }
    bool Yes(int field) const { return Number(field, 0) != 0; }
    const Bytes *Find(int field) const {
        for (auto it = m_strings.rbegin(); it != m_strings.rend(); ++it)
            if (it->first == field)
                return &it->second;
        return nullptr;
    }
    std::string Text(int field) const { const Bytes *b = Find(field); return b ? ToText(*b) : ""; }
    std::optional<ReadFields> Inner(int field) const {
        const Bytes *b = Find(field);
        return b ? std::optional<ReadFields>(ReadFields(*b)) : std::nullopt;
    }
    std::vector<ReadFields> All(int field) const {
        std::vector<ReadFields> l;
        for (const auto &[f, b] : m_strings)
            if (f == field)
                l.emplace_back(b);
        return l;
    }

private:
    std::vector<std::pair<int, uint64_t>> m_numbers;
    std::vector<std::pair<int, Bytes>> m_strings;
};
