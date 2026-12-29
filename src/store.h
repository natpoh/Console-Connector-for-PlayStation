//
// The pairing file, shared with FlatVR's other PlayStation program.
#pragma once

#include "pairing.h"

class Store {
public:
    // A file that is not there is an empty one.
    explicit Store(std::wstring path);

    const std::vector<Paired> &All() const { return m_all; }
    // Empty: the first one. Throws where there is none.
    const Paired &Find(const std::string &name) const;
    void Keep(const Paired &p);
    void Forget(const std::string &name);

    // An entry that lacks what we need (an older helper's, say). It is no pairing to us, but it may
    // be one to the other program: it is written back as it was.
    struct Foreign {
        std::string name, id, lines;
    };
    static std::vector<Paired> Read(const std::string &text, std::vector<Foreign> *foreign = nullptr);
    static std::string Write(const std::vector<Paired> &all, const std::vector<Foreign> &foreign = {});

private:
    void Save() const;
    std::wstring m_path;
    std::vector<Paired> m_all;
    std::vector<Foreign> m_foreign;
};
