//
// Console Connector for PlayStation: a PlayStation 4 or 5 by Remote Play, for FlatVR. It
// has no window; it is told what to do by its command line and stdin, and
// answers in JSON lines. Where the protocol comes from is written in PROTOCOL.md.
#include "commands.h"
#include "discovery.h"
#include "json_out.h"
#include "log.h"

#include <windows.h>

#include <objbase.h>

#include <fcntl.h>
#include <io.h>

#include <charconv>
#include <cmath>
#include <cstdio>

namespace {

std::string Utf8(const std::wstring &w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr);
    return s;
}

JsonLine PairedLine(const Paired &p) {
    JsonLine l("paired");
    l.Add("name", p.name).Add("id", p.id).Add("host", p.host).Add("type", p.type);
    return l;
}

int Discover(const Options &o) {
    Discovery::Ask(Discovery::Networks(), o.Text("host"), o.Seconds("seconds", 2000, 60), kNever, [](const Discovery::Answer &a) {
        JsonLine("console").Add("name", a.Name()).Add("type", a.Type()).Add("host", a.host).Add("id", a.Id())
            .Add("system_version", a.System()).Add("ready", a.On()).Add("app", a.Get("running-app-name")).Send();
        return false;
    });
    JsonLine("done").Send();
    return 0;
}

int Pair(const Options &o) {
    const std::string host = o.Needed("host"), pin = o.Needed("pin");
    if (pin.size() != 8 || pin.find_first_not_of("0123456789") != std::string::npos)
        throw Trouble("The number on the console's screen has eight digits");
    const std::optional<Bytes> account = Unbase64(o.Needed("account"));
    if (!account || account->size() != 8)
        throw Trouble("The PSN account number is not one", "Sign in again");
    Store store(o.NeededPath("store"));
    const std::optional<Discovery::Answer> a = Discovery::AskOne(host, 1500, kNever);
    if (!a || !a->On())
        throw Trouble(a ? "The console is in rest mode" : "The console at " + host + " does not answer", "Turn it on (not rest mode)");
    JsonLine("pairing").Add("host", host).Add("type", a->Type()).Send();
    const Paired p = Pairing::Pair(host, static_cast<uint32_t>(std::stoul(pin)), *account, Dialect::Of(a->Ps5(), a->System()));
    store.Keep(p);
    PairedLine(p).Send();
    return 0;
}

int List(const Options &o) {
    const Store store(o.NeededPath("store"));
    for (const Paired &p : store.All())
        PairedLine(p).Send();
    JsonLine("done").Send();
    return 0;
}

int Forget(const Options &o) {
    Store(o.NeededPath("store")).Forget(o.Needed("name"));
    JsonLine("forgot").Add("name", o.Text("name")).Send();
    return 0;
}

int Wake(const Options &o) {
    const Store store(o.NeededPath("store"));
    const Paired &p = store.Find(o.Needed("name"));
    const std::string host = o.Text("host").empty() ? p.host : o.Text("host");
    for (int i = 0; i < 3; i++) {   // (a datagram may be lost, and nothing answers it)
        Discovery::SendWake(host, p.registKey, p.Ps5());
        Sleep(100);
    }
    JsonLine("waking").Add("host", host).Send();
    return 0;
}

// Needs neither a console nor a network: whoever fetched the exe sees that Windows starts it.
int Version() {
    JsonLine("version").Add("name", BRIDGE_NAME).Add("version", BRIDGE_VERSION).Send();
    return 0;
}

int Run(int count, wchar_t **words) {
    const std::string command = count > 1 ? Utf8(words[1]) : "";
    const auto with = [&](const std::set<std::string> &values, const std::set<std::string> &switches = {}) {
        return Options(count - 2, words + 2, values, switches);
    };
    if (command == "version") {
        with({});
        return Version();
    }
    if (command == "discover")
        return Discover(with({"host", "seconds"}));
    if (command == "pair")
        return Pair(with({"store", "host", "pin", "account"}));
    if (command == "list")
        return List(with({"store"}));
    if (command == "forget")
        return Forget(with({"store", "name"}));
    if (command == "wake")
        return Wake(with({"store", "name", "host"}));
    if (command == "stream")
        return StreamCommand(with({"store", "name", "host", "share", "adapter", "height", "fps", "bitrate", "dump", "seconds"},
                                  {"wake", "no-audio", "no-pad", "verbose"}));
    throw Trouble(command.empty() ? "No command is given" : "There is no command " + command,
                  "The commands: discover, pair, list, forget, wake, stream, version");
}

} // namespace

Options::Options(int count, wchar_t **words, const std::set<std::string> &values, const std::set<std::string> &switches) {
    for (int i = 0; i < count; i++) {
        const std::string word = Utf8(words[i]);
        const std::string name = word.rfind("--", 0) == 0 ? word.substr(2) : "";
        if (switches.count(name)) {
            m_all[name];
        } else if (values.count(name)) {
            if (i + 1 >= count)
                throw Trouble("The option --" + name + " needs a value");
            m_all[name] = words[++i];
        } else {
            // (it is not repeated: a number or an account may stand in the wrong place)
            throw Trouble(name.empty() ? "A word on the command line belongs to no option" : "There is no option --" + name);
        }
    }
}

std::wstring Options::Wide(const std::string &name) const {
    const auto it = m_all.find(name);
    return it == m_all.end() ? L"" : it->second;
}

std::string Options::Text(const std::string &name) const { return Utf8(Wide(name)); }

std::wstring Options::NeededPath(const std::string &name) const {
    if (Wide(name).empty())
        throw Trouble("The option --" + name + " is needed");
    return Wide(name);
}

std::string Options::Needed(const std::string &name) const { return Utf8(NeededPath(name)); }

int Options::Number(const std::string &name, int otherwise, int least, int most) const {
    if (!Has(name))
        return otherwise;
    const std::string s = Text(name);
    const bool number = !s.empty() && s.size() < 9 && s.find_first_not_of("0123456789") == std::string::npos;
    const int n = number ? std::stoi(s) : -1;
    if (n < least || n > most)
        throw Trouble("The option --" + name + " takes a number from " + std::to_string(least) + " to " + std::to_string(most));
    return n;
}

int64_t Options::Seconds(const std::string &name, int64_t otherwiseMs, int most) const {
    if (!Has(name))
        return otherwiseMs;
    const std::string s = Text(name);
    double v = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v, std::chars_format::fixed);
    if (error != std::errc() || end != s.data() + s.size() || !(v >= 0.1 && v <= most))   // ("nan" is a number to it)
        throw Trouble("The option --" + name + " takes seconds from 0.1 to " + std::to_string(most) + ", with a dot for a fraction");
    return std::llround(v * 1000);
}

std::string Sentences(const Trouble &t) {
    const auto ended = [](const std::string &s) { return s.empty() || s.back() == '?' || s.back() == '.' ? s : s + "."; };
    return ended(t.what()) + (t.hint.empty() ? "" : " " + ended(t.hint));
}

int wmain(int count, wchar_t **words) {
    _setmode(_fileno(stdout), _O_BINARY);
    LogCrashes();
    const auto fail = [&](const std::string &s) {
        SendError(s);
        if (count > 1 && std::wstring(words[1]) == L"stream")   // (what others say may name an address)
            Log("ended with an error: " + s);
    };
    WSADATA wsa;
    int code = 1;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        SendError("Windows' networking did not start.");
    } else {
        try {
            code = Run(count, words);
        } catch (const Trouble &t) {
            fail(Sentences(t));
        } catch (const Broken &e) {
            fail(std::string("The network failed: ") + e.what() + ".");
        } catch (const std::exception &e) {
            fail(std::string("The bridge failed: ") + e.what() + ". Report this.");
        }
    }
    // (at once: a thread may still wait for a line on stdin)
    std::fflush(stderr);
    _exit(code);
}
