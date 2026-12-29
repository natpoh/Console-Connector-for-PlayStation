#include "session.h"

#include "log.h"
#include "stream.h"

namespace {
// The console goes on being in use for some seconds after a session was left: 6 to 12 were seen. PROTOCOL.md, 8.
constexpr int64_t kBusyNs = 20 * kSecond;
} // namespace

// ── the gate ────────────────────────────────────────────────────────────────

void Gate::End(std::optional<Trouble> t, const std::string &who) {
    Change([&] {
        if (over)
            return;
        why = std::move(t);
        by = who;
        endedNs = NowNs();
        over = true;
    });
}

void Gate::Change(const std::function<void()> &f) {
    std::lock_guard<std::mutex> hold(m_lock);
    f();
    m_change.notify_all();
}

void Gate::Hold() {
    std::unique_lock<std::mutex> hold(m_lock);
    m_change.wait(hold, [this] { return over.load(); });
}

void Gate::Await(int64_t ms, const char *hint, const std::function<bool()> &ready) {
    std::unique_lock<std::mutex> hold(m_lock);
    if (!m_change.wait_for(hold, std::chrono::milliseconds(ms), [&] { return over || ready(); }))
        throw Trouble("The console did not answer in time", hint);
    Check();
}

void Gate::Pause(int64_t ms) {
    std::unique_lock<std::mutex> hold(m_lock);
    m_change.wait_for(hold, std::chrono::milliseconds(ms), [this] { return over.load(); });
    Check();
}

// ── the session ─────────────────────────────────────────────────────────────

Session::Session(Paired console, std::string host, const Dialect &d, const Wish &wish, GameSink sink)
    : m_console(std::move(console)), m_host(std::move(host)), m_first(d), m_wish(wish), m_sink(std::move(sink)) {}

Session::~Session() = default;

std::shared_ptr<Stream> Session::Now() {
    std::lock_guard<std::mutex> hold(m_lock);
    return m_stream;
}

std::shared_ptr<Control> Session::Line() {
    std::lock_guard<std::mutex> hold(m_lock);
    return m_control;
}

Session::Ending Session::Run() {
    try {
        Play();
        m_gate.Hold();
    } catch (const Gate::Over &) {
    } catch (const Trouble &t) {
        m_gate.End(t, t.what());
    } catch (const TimedOut &e) {
        m_gate.End(Trouble("The console did not answer", "Is it on, and on the same network?"), e.what());
    } catch (const Broken &e) {
        m_gate.End(Trouble("The connection to the console broke off", "Check that it is on, and the network"), std::string("it broke off: ") + e.what());
    }
    Close();
    return {m_gate.why, m_gate.by};
}

// Whoever ended it, the console is told, so that it lets go of the session.
void Session::Close() {
    const auto s = Now();
    const auto c = Line();
    const int64_t at = m_gate.endedNs, begun = NowNs();
    std::string left;
    m_sink.note("over: " + m_gate.by + (m_enteredNs ? "; the session lasted " + Span(at - m_enteredNs) : "; there was no session yet"));
    if (s)
        m_sink.note("last from the console: " + s->Last(at) + "; " + c->Last(at));
    if (s) {
        left = s->Goodbye();
        s->Close();
    }
    if (c)
        left += (left.empty() ? "" : "; ") + c->Close();
    if (!left.empty())
        m_sink.note("left in " + std::to_string((NowNs() - begun) / kMs) + " ms: " + left);
}

void Session::Enter() {
    m_leave = Leave::Ask(m_console, m_host, m_first, m_gate.over);
    const Dialect &d = *m_leave->dialect;
    m_sink.note(std::string("a session in version ") + d.version);
    m_cipher.emplace(PortCipher::ForSession(d, m_leave->nonce, m_console.rpKey));
    Sleep(10);
    const auto control = std::make_shared<Control>(
        m_host, *m_cipher, d,
        Control::Sink{[this](const std::string &id) { m_gate.Change([&] { m_id = id; }); },
                      [this](bool wrong) {
                          m_gate.Change([&] { m_passcodeAsked = true; });
                          m_sink.passcode(wrong);
                      },
                      [this](bool on) { m_sink.note(on ? "what is on the console's screen may not be shown" : "it may be shown again"); },
                      [this](const std::string &why) {
                          m_gate.End(Trouble("The console ended the session"), "control connection: " + why);
                      }},
        m_gate.over);
    {
        std::lock_guard<std::mutex> hold(m_lock);
        m_control = control;
    }
    control->Open(m_console.registKey);
}

void Session::Play() {
    const int64_t begun = NowNs();
    for (bool busy = false;; busy = true)
        try {
            Enter();
            if (busy)
                m_sink.note("the console let us in after " + Span(NowNs() - begun));
            break;
        } catch (const Trouble &t) {
            if (!t.passing || NowNs() - begun >= kBusyNs)
                throw;
            if (!busy) {
                m_sink.note("the console says that it is in use: asking again for " + Span(kBusyNs));
                m_sink.busy(static_cast<int>(kBusyNs / kSecond));
            }
            m_gate.Pause(1000);
        }
    m_enteredNs = NowNs();
    const auto control = Line();
    // The passcode is only asked for before the id comes; then the person looks for it, up to five minutes.
    m_gate.Await(10'000, "Try again in a minute", [this] { return !m_id.empty() || m_passcodeAsked; });
    m_gate.Await(300'000, "Close Remote Play on the console and try again", [this] { return !m_id.empty(); });
    m_sink.console(control->Server());
    if (control->Server() == 0 && m_wish.height > 720) {
        m_sink.note("a plain PS4: 720p");
        m_wish.height = 720;
    }
    Link link;
    try {
        link = LinkTest(m_host, m_gate.over).Run();
    } catch (const Broken &e) {
        m_gate.Check();
        m_sink.note(std::string("no link test: ") + e.what());
    }
    m_sink.note("link: " + std::to_string(link.toUs) + " to us, " + std::to_string(link.fromUs) + " from us, " +
                std::to_string(link.rttUs) + " us");
    const auto stream = std::make_shared<Stream>(m_host, *m_leave->dialect, m_id, *m_cipher, link, m_wish, m_sink, m_gate);
    {
        std::lock_guard<std::mutex> hold(m_lock);
        m_stream = stream;
    }
    m_gate.Check();
    stream->Open();
}

// ── the person ──────────────────────────────────────────────────────────────

bool Session::Rest() {
    const auto c = Line();
    if (!c || m_gate.over)
        return false;
    try {
        c->Rest();
        Sleep(100);   // (closed at once, the connection could take the word down with it)
        return true;
    } catch (const Broken &) {
        return false;
    }
}

bool Session::Passcode(const std::string &digits) {
    const auto c = Line();
    if (!c || !m_passcodeAsked)
        return false;
    try {
        c->Passcode(digits);
    } catch (const Broken &) {
    }
    return true;
}

void Session::Pad(const PadState &p) {
    if (const auto s = Now())
        s->Pad(p);
}

void Session::WantKeyPicture() {
    if (const auto s = Now())
        s->WantKeyPicture();
}
