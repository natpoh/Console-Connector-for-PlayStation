//
// Enough JSON to read the check values and the launch text. Numbers are left as they are written.
#pragma once

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

struct Json {
    std::string text;                 // of a string or a number
    std::vector<Json> list;
    std::map<std::string, Json> map;

    const Json &operator[](const std::string &k) const { return map.at(k); }
    const Json &operator[](size_t i) const { return list.at(i); }

    static Json Read(const std::string &s) {
        size_t i = 0;
        return One(s, i);
    }

private:
    static void Space(const std::string &s, size_t &i) { while (i < s.size() && std::string(" \t\r\n,:").find(s[i]) != std::string::npos) i++; }
    static Json One(const std::string &s, size_t &i) {
        Json j;
        Space(s, i);
        const char c = s.at(i);
        if (c == '{' || c == '[') {
            for (i++, Space(s, i); s.at(i) != '}' && s.at(i) != ']'; Space(s, i)) {
                if (c == '[') {
                    j.list.push_back(One(s, i));
                } else {
                    const std::string key = One(s, i).text;
                    j.map[key] = One(s, i);
                }
            }
            i++;
        } else if (c == '"') {
            for (i++; s.at(i) != '"'; i++)
                j.text += s[i] != '\\' ? s[i] : s.at(++i) == 'n' ? '\n' : s[i] == 'r' ? '\r' : s[i];
            i++;
        } else {
            while (i < s.size() && std::string(",]} \r\n").find(s[i]) == std::string::npos)
                j.text += s[i++];
            if (j.text.empty())
                throw std::runtime_error("not JSON");
        }
        return j;
    }
};
