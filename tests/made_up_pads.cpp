#include "made_up_pads.h"

#include <cstdio>
#include <map>
#include <sstream>

namespace {

struct Pad {
    HidFound found;
    bool held = false;
    Bytes report;
    std::map<int, Bytes> features;
};

struct Script {
    std::mutex lock;
    std::wstring file;
    FILE *in = nullptr, *out = nullptr;
    std::string rest;
    std::map<std::string, Pad> pads;
    std::map<std::string, std::map<int, Bytes>> features;
    int xbox = -1;

    void Take(const std::string &line) {
        std::istringstream s(line);
        std::string what, key, a, b;
        s >> what >> key >> a >> b;
        if (what == "feature") {
            features[key][std::stoi(a, nullptr, 16)] = Unhex(b).value();
        } else if (what == "plug" || what == "held") {
            Pad p;
            const std::string path = a == "usb" ? "\\\\?\\HID#VID_054C&PID_" + b + "&MI_03#" + key
                                                : "\\\\?\\HID#{00001124-0000-1000-8000-00805f9b34fb}_VID&0002054c_PID&" + b + "#" + key;
            if (!Hid::OfPath(std::wstring(path.begin(), path.end()), &p.found))
                throw std::runtime_error("a path that says nothing");
            p.held = what == "held";
            p.features = features[key];
            pads[key] = p;
        } else if (what == "unplug") {
            if (key == "xbox")
                xbox = -1;
            pads.erase(key);
        } else if (what == "xbox") {
            xbox = std::stoi(key, nullptr, 16);
        } else if (pads.count(what)) {
            pads[what].report = key == "silent" ? Bytes() : Unhex(key).value();
        }
    }
    void Refresh() {   // (with the lock held)
        char c[4096];
        if (!in)
            in = _wfsopen(file.c_str(), L"rb", _SH_DENYNO);
        while (in) {
            const size_t n = std::fread(c, 1, sizeof(c), in);
            if (!n)
                return std::clearerr(in);
            rest.append(c, n);
            for (size_t end; (end = rest.find('\n')) != std::string::npos; rest.erase(0, end + 1))
                Take(rest.substr(0, end));
        }
    }
};
Script &script = *new Script;   // (never taken away: threads may outlive main)

class MadeUp : public HidDevice {
public:
    explicit MadeUp(std::string key) : m_key(std::move(key)) {}
    int Read(uint8_t *to, size_t room) override {
        std::lock_guard<std::mutex> hold(script.lock);
        script.Refresh();
        const auto p = script.pads.find(m_key);
        if (p == script.pads.end())
            return -1;
        const Bytes &r = p->second.report;
        if (r.empty() || r.size() > room || NowNs() - m_sent < 4 * kMs)
            return 0;
        m_sent = NowNs();
        std::copy(r.begin(), r.end(), to);
        return static_cast<int>(r.size());
    }
    bool Write(const Bytes &report) override {
        std::lock_guard<std::mutex> hold(script.lock);
        std::fprintf(script.out, "%s %s\n", m_key.c_str(), Hex(report).c_str());
        std::fflush(script.out);
        return true;
    }
    Bytes Feature(uint8_t id) override {
        std::lock_guard<std::mutex> hold(script.lock);
        const auto &f = script.pads[m_key].features;
        return f.count(id) ? f.at(id) : Bytes();
    }

private:
    const std::string m_key;
    int64_t m_sent = 0;
};

} // namespace

void MadeUpPads(PadIn::Source *s) {
    wchar_t name[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"BRIDGE_PADS", name, MAX_PATH))
        return;
    script.file = name;
    script.out = _wfsopen((script.file + L".out").c_str(), L"wb", _SH_DENYNO);
    s->list = [] {
        std::lock_guard<std::mutex> hold(script.lock);
        script.Refresh();
        std::vector<HidFound> l;
        for (const auto &[key, p] : script.pads)
            l.push_back(p.found);
        return l;
    };
    s->open = [](const HidFound &f, bool *held) -> std::unique_ptr<HidDevice> {
        std::lock_guard<std::mutex> hold(script.lock);
        for (const auto &[key, p] : script.pads)
            if (p.found.path == f.path && !(*held = p.held))
                return std::make_unique<MadeUp>(key);
        return nullptr;
    };
    s->get = [](DWORD slot, XINPUT_STATE *to) -> DWORD {
        std::lock_guard<std::mutex> hold(script.lock);
        script.Refresh();
        *to = {};
        to->Gamepad.wButtons = static_cast<WORD>(script.xbox);
        return slot == 1 && script.xbox >= 0 ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
    };
    s->set = [](DWORD, XINPUT_VIBRATION *v) -> DWORD {
        std::lock_guard<std::mutex> hold(script.lock);
        std::fprintf(script.out, "xbox %d %d\n", v->wLeftMotorSpeed / 257, v->wRightMotorSpeed / 257);
        std::fflush(script.out);
        return ERROR_SUCCESS;
    };
}
