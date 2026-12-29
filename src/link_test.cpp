#include "link_test.h"

#include <algorithm>

namespace {
constexpr int kPort = 9297;
constexpr int kIpAndUdp = 28;
constexpr int kTests = 8, kOthers = 1;   // channels
constexpr int kTries = 3;

Fields Test(int command, int field, const Fields &f) { return Fields().Put(1, 12).Put(14, Fields().Put(1, command).Put(field, f)); }
} // namespace

Fields Goodbye(const std::string &why) { return Fields().Put(1, 8).Put(10, Fields().Put(1, why)); }

LinkTest::LinkTest(const std::string &host, const Flag &stop)
    : m_stop(stop), m_talk(host, kPort,
                           {[this](int kind, const Bytes &m) {
                                if (kind != Talk::kMessage)
                                    return;
                                std::lock_guard<std::mutex> hold(m_lock);
                                m_messages.emplace_back(m);
                                m_change.notify_all();
                            },
                            [this](const uint8_t *d, size_t length, int64_t) {
                                std::lock_guard<std::mutex> hold(m_lock);
                                m_media.push_back({Bytes(d, d + length), NowNs()});
                                m_change.notify_all();
                            },
                            [this](const std::string &why) {
                                std::lock_guard<std::mutex> hold(m_lock);
                                m_gone = why;
                                m_change.notify_all();
                            }},
                           stop) {}

Link LinkTest::Run() {
    m_talk.Open();
    m_talk.Send(kOthers, Fields().Put(1, 31).Put(31, Fields().Put(1, 9)));
    WaitFor(5000, [](const ReadFields &m) { return m.Number(1) == 32; });
    // (fields 2 to 4 there but empty; the key and its signature left out)
    m_talk.Send(kOthers, Fields().Put(1, 0).Put(2, Fields().Put(1, 9).Put(2, "").Put(3, "").Put(4, "")));
    WaitFor(5000, [](const ReadFields &m) { return m.Number(1) == 1; });

    const auto echo = [&](bool on) { Arrive(m_talk.Send(kTests, Test(0, 2, Fields().Put(1, on)))); };
    echo(true);
    int64_t sum = 0;
    int came = 0;
    for (int i = 0; i < 10; i++) {
        const int64_t ns = Probe(i, Link::kLeast - kIpAndUdp, 500);
        if (ns >= 0) {
            sum += ns;
            came++;
        }
    }
    echo(false);
    if (came == 0)
        throw Broken("no probe came back");
    Link link;
    link.rttUs = sum / came / 1000;
    const int64_t patience = std::clamp<int64_t>(link.rttUs * 5 / 1000, 5, 500);

    int request = 0;
    link.toUs = Largest([&](int size) {
        {
            std::lock_guard<std::mutex> hold(m_lock);
            m_media.clear();
        }
        const uint32_t number = ++request;
        // (a request that was lost holds up all that come after it: only one that arrived counts)
        Arrive(m_talk.Send(kTests, Test(1, 3, Fields().Put(1, number).Put(2, size).Put(4, 1))));
        return Answered(patience, [&](const Bytes &d) {
            return (d[0] & 15) == 2 && d.size() == static_cast<size_t>(size - kIpAndUdp) && Get16(&d[3]) == (number & 0xffff);
        }) >= 0;
    });
    m_talk.Send(kTests, Test(4, 5, Fields().Put(1, 1).Put(2, link.toUs).Put(3, true).Put(4, link.toUs)));
    WaitFor(2000, [](const ReadFields &m) {
        const auto t = m.Inner(14);
        return m.Number(1) == 12 && t && t->Number(1) == 4;
    });
    int n = 0;
    link.fromUs = Largest([&](int size) { return Probe(n++, size - kIpAndUdp, patience) >= 0; });
    Arrive(m_talk.Send(kTests, Test(4, 5, Fields().Put(1, 2).Put(2, link.fromUs).Put(3, false).Put(4, link.toUs))));
    m_talk.Send(kOthers, Goodbye("done"));
    m_talk.Close();
    return link;
}

// The largest size that passes, between the least and the most; the most first.
int LinkTest::Largest(const std::function<bool(int)> &passes) {
    const auto tried = [&](int size) {
        for (int i = 0; i < kTries; i++)
            if (passes(size))
                return true;
        return false;
    };
    if (tried(Link::kMost))
        return Link::kMost;
    int good = Link::kLeast, bad = Link::kMost;
    while (bad - good > 4) {
        const int size = (good + bad) / 2;
        (tried(size) ? good : bad) = size;
    }
    return good;
}

int64_t LinkTest::Probe(int n, int bytes, int64_t waitMs) {
    const uint32_t mark = Random32();
    Bytes m(bytes);
    m[0] = 3;
    Set32(&m[5], static_cast<uint32_t>(n) << 21 | 0x7ff << 10);
    m[9] = 0xff;
    Set32(&m[22], mark);
    const int64_t sent = NowNs();
    m_talk.Raw(m);
    const int64_t back =
        Answered(waitMs, [&](const Bytes &d) { return (d[0] & 15) == 3 && d.size() >= 26 && Get32(&d[22]) == mark; });
    return back < 0 ? -1 : back - sent;
}

int64_t LinkTest::Answered(int64_t waitMs, const IsRight &right) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    std::unique_lock<std::mutex> hold(m_lock);
    for (;;) {
        Look();
        while (!m_media.empty()) {
            const Arrived a = std::move(m_media.front());
            m_media.pop_front();
            if (right(a.d))
                return a.ns;
        }
        if (m_change.wait_until(hold, end) == std::cv_status::timeout && m_media.empty())
            return -1;
    }
}

void LinkTest::WaitFor(int64_t ms, const std::function<bool(const ReadFields &)> &right) {
    const int64_t end = NowNs() + ms * kMs;
    while (NowNs() < end) {
        m_talk.Tick();
        std::unique_lock<std::mutex> hold(m_lock);
        Look();
        if (m_messages.empty())
            m_change.wait_for(hold, std::chrono::milliseconds(20));
        while (!m_messages.empty()) {
            const ReadFields m = std::move(m_messages.front());
            m_messages.pop_front();
            if (right(m))
                return;
        }
    }
    throw Broken("a step without an answer");
}

void LinkTest::Arrive(uint32_t sent) {
    const int64_t end = NowNs() + kSecond;
    while (!m_talk.Confirmed(sent)) {
        {
            std::lock_guard<std::mutex> hold(m_lock);
            Look();
        }
        if (NowNs() > end)
            throw Broken("a step not confirmed");
        Sleep(1);
        m_talk.Tick();
    }
}

void LinkTest::Look() {
    if (m_stop)
        throw Broken("given up");
    if (!m_gone.empty())
        throw Broken(m_gone);
}
