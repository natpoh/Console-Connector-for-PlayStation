#include "dialect.h"

#include <windows.h>

#include <map>
#include <sstream>

const Dialect kPs4System5 = {"8.0", false, true, "ps4_old", "/sce/rp/regist", "/sce/rp/session", "/sce/rp/session/ctrl"};
const Dialect kPs4System7 = {"9.0", false, true, "ps4_old", "/sce/rp/regist", "/sce/rp/session", "/sce/rp/session/ctrl"};
const Dialect kPs4 = {"10.0", false, false, "ps4", "/sie/ps4/rp/sess/rgst", "/sie/ps4/rp/sess/init", "/sie/ps4/rp/sess/ctrl"};
const Dialect kPs5 = {"1.0", true, false, "ps5", "/sie/ps5/rp/sess/rgst", "/sie/ps5/rp/sess/init", "/sie/ps5/rp/sess/ctrl"};

const Dialect &Dialect::Of(bool ps5, const std::string &system) {
    if (ps5)
        return kPs5;
    const bool number = !system.empty() && system.size() < 10 && system.find_first_not_of("0123456789") == std::string::npos;
    const int n = number ? std::stoi(system) : 0;
    if (!number || n >= 8'000'000)
        return kPs4;
    return n >= 7'000'000 ? kPs4System7 : kPs4System5;
}

const Dialect *Dialect::OfVersion(const std::string &version) {
    for (const Dialect *d : {&kPs4System5, &kPs4System7, &kPs4, &kPs5})
        if (version == d->version)
            return d;
    return nullptr;
}

const std::vector<Bytes> &FixedKeys::Table(const std::string &name) {
    static const auto all = [] {
        std::map<std::string, std::vector<Bytes>> m;
        const HRSRC found = FindResourceW(nullptr, L"FIXED_KEYS", RT_RCDATA);
        const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
        if (!loaded)
            throw Trouble("This build cannot talk to consoles", "It comes without their fixed keys");
        std::istringstream lines(std::string(static_cast<const char *>(LockResource(loaded)), SizeofResource(nullptr, found)));
        std::string line, key, value;
        while (std::getline(lines, line)) {
            std::istringstream words(line);
            if (line[0] != '#' && words >> key >> value)
                m[key].push_back(Unhex(value).value());
        }
        return m;
    }();
    return all.at(name);
}

const Bytes &FixedKeys::One(const std::string &name) { return Table(name).at(0); }
