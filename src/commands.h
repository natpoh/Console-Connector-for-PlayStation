//
// The commands of the bridge, and what they have in common.
#pragma once

#include "store.h"

#include <set>

// `--name value`, or `--name` alone for a switch.
class Options {
public:
    // Those that take a value, and those that do not. Throws where another is given.
    Options(int count, wchar_t **words, const std::set<std::string> &values, const std::set<std::string> &switches);

    bool Has(const std::string &name) const { return m_all.count(name) != 0; }
    std::string Text(const std::string &name) const;            // UTF-8; empty where it is not given
    std::wstring Wide(const std::string &name) const;
    std::string Needed(const std::string &name) const;          // throws where it is not given
    std::wstring NeededPath(const std::string &name) const;
    int Number(const std::string &name, int otherwise, int least, int most) const;
    // Seconds, whole or with a dot ("1.5", whatever the PC's language), in milliseconds.
    int64_t Seconds(const std::string &name, int64_t otherwiseMs, int most) const;

private:
    std::map<std::string, std::wstring> m_all;
};

// Both parts of a trouble as whole sentences.
std::string Sentences(const Trouble &t);

int StreamCommand(const Options &o);
