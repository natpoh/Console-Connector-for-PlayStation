#include "repair.h"

namespace {

struct Tables {
    uint8_t product[256][256] = {};
    uint8_t inverse[256] = {};
    Tables() {
        int exp[510], log[256] = {}, v = 1;
        for (int i = 0; i < 255; i++) {
            exp[i] = exp[i + 255] = v;
            log[v] = i;
            v <<= 1;
            if (v > 255)
                v ^= 0x11d;
        }
        for (int a = 1; a < 256; a++) {
            inverse[a] = static_cast<uint8_t>(exp[255 - log[a]]);
            for (int b = 1; b < 256; b++)
                product[a][b] = static_cast<uint8_t>(exp[log[a] + log[b]]);
        }
    }
};
const Tables t;

// to += c * from
void Add(Bytes &to, const Bytes &from, uint8_t c) {
    const uint8_t *row = t.product[c];
    for (size_t n = 0; n < to.size(); n++)
        to[n] ^= row[from[n]];
}

} // namespace

uint8_t Repair::Share(int i, int j, int m) { return t.inverse[(i ^ (m + j)) & 0xff]; }

bool Repair::Mend(std::vector<Bytes> &units, size_t k) {
    const size_t m = units.size() - k;
    std::vector<int> missing, with;
    for (size_t j = 0; j < k; j++)
        if (units[j].empty())
            missing.push_back(static_cast<int>(j));
    const size_t n = missing.size();
    if (n == 0)
        return true;
    for (size_t i = 0; i < m && with.size() < n; i++)
        if (!units[k + i].empty())
            with.push_back(static_cast<int>(i));
    if (with.size() < n || units.size() > 256)
        return false;
    // Each repair unit used, less what the units that came put into it,
    std::vector<Bytes> left;
    for (const int i : with) {
        Bytes sum = units[k + i];
        for (size_t j = 0; j < k; j++)
            if (!units[j].empty())
                Add(sum, units[j], Share(i, static_cast<int>(j), static_cast<int>(m)));
        left.push_back(std::move(sum));
    }
    // is what the missing ones put into it: n equations.
    std::vector<Bytes> a(n, Bytes(n));
    for (size_t r = 0; r < n; r++)
        for (size_t c = 0; c < n; c++)
            a[r][c] = Share(with[r], missing[c], static_cast<int>(m));
    for (size_t c = 0; c < n; c++) {
        size_t p = c;
        while (p < n && a[p][c] == 0)
            p++;
        if (p == n)
            return false;
        std::swap(a[p], a[c]);
        std::swap(left[p], left[c]);
        const uint8_t *by = t.product[t.inverse[a[c][c]]];
        for (uint8_t &x : a[c])
            x = by[x];
        for (uint8_t &x : left[c])
            x = by[x];
        for (size_t r = 0; r < n; r++)
            if (r != c && a[r][c]) {
                const uint8_t f = a[r][c];
                Add(a[r], a[c], f);
                Add(left[r], left[c], f);
            }
    }
    for (size_t i = 0; i < n; i++)
        units[missing[i]] = std::move(left[i]);
    return true;
}
