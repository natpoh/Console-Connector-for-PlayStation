#include "store.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <sstream>

namespace {

// Whether two entries are of one console.
bool Same(const std::string &id, const std::string &name, const Paired &p) {
    return id.empty() || p.id.empty() ? name == p.name : id == p.id;
}

} // namespace

Store::Store(std::wstring path) : m_path(std::move(path)) {
    std::ifstream f(m_path, std::ios::binary);
    std::stringstream text;
    if (f)
        text << f.rdbuf();
    m_all = Read(text.str(), &m_foreign);
}

std::vector<Paired> Store::Read(const std::string &text, std::vector<Foreign> *foreign) {
    std::vector<Paired> all;
    Paired p;
    std::string own;   // the entry's lines
    const auto done = [&] {
        while (!p.registKey.empty() && p.registKey.back() == 0)
            p.registKey.pop_back();
        if (!p.registKey.empty() && p.rpKey.size() == 16)
            all.push_back(p);
        else if (foreign && !own.empty())
            foreign->push_back({p.name, p.id, own});
        p = Paired();
        own.clear();
    };
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        line = Trim(line);
        if (line.size() >= 9 && line.compare(line.size() - 9, 9, "[console]") == 0) {   // (whatever an editor put before it)
            done();
            continue;
        }
        const size_t is = line.find('=');
        if (line.empty() || line[0] == '#' || is == std::string::npos)
            continue;
        own += line + "\n";
        const std::string name = line.substr(0, is), value = line.substr(is + 1);
        if (name == "name") p.name = value;
        else if (name == "id") p.id = Lower(value);
        else if (name == "host") p.host = value;
        else if (name == "type") p.type = value;
        else if (name == "regist_key") p.registKey = Unhex(value).value_or(Bytes());
        else if (name == "rp_key") p.rpKey = Unhex(value).value_or(Bytes());
    }
    done();
    return all;
}

std::string Store::Write(const std::vector<Paired> &all, const std::vector<Foreign> &foreign) {
    std::string s = "# PlayStation consoles paired with FlatVR. The keys open them: do not share this file.\n";
    const auto line = [&](const char *name, std::string value) {
        value.erase(std::remove_if(value.begin(), value.end(), [](char c) { return c == '\n' || c == '\r'; }), value.end());
        s += std::string(name) + "=" + value + "\n";
    };
    for (const Paired &p : all) {
        s += "\n[console]\n";
        line("name", p.name);
        line("id", p.id);
        line("host", p.host);
        line("type", p.type);
        Bytes key = p.registKey;
        key.resize(16);
        line("regist_key", Hex(key));
        line("rp_key", Hex(p.rpKey));
    }
    for (const Foreign &f : foreign)
        s += "\n[console]\n" + f.lines;
    return s;
}

const Paired &Store::Find(const std::string &name) const {
    for (const Paired &p : m_all)
        if (name.empty() || p.name == name)
            return p;
    throw name.empty() ? Trouble("No console is paired", "Pair with it first") : Trouble("This console is not paired", "Pair with it first");
}

void Store::Keep(const Paired &p) {
    std::erase_if(m_foreign, [&](const Foreign &f) { return Same(f.id, f.name, p); });
    const auto old = std::find_if(m_all.begin(), m_all.end(), [&](const Paired &o) { return Same(o.id, o.name, p); });
    if (old == m_all.end())
        m_all.push_back(p);
    else
        *old = p;
    Save();
}

void Store::Forget(const std::string &name) {
    if (name.empty())
        throw Trouble("Which console is to be forgotten?");
    const Paired gone = Find(name);
    std::erase_if(m_foreign, [&](const Foreign &f) { return Same(f.id, f.name, gone); });
    std::erase_if(m_all, [&](const Paired &p) { return p.name == name; });
    Save();
}

void Store::Save() const {
    const std::wstring beside = m_path + L".new";
    std::ofstream f(beside, std::ios::binary);
    f << Write(m_all, m_foreign);
    f.close();
    if (!f || !MoveFileExW(beside.c_str(), m_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(beside.c_str());
        throw Trouble("The pairing could not be saved", "Check that there is room on the disk, and that its folder can be written to");
    }
}
