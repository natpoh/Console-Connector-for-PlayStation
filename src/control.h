//
// The connection a session hangs on: it gives the stream its id, asks for the
// passcode, and is alive for as long as the session is. PROTOCOL.md, 5 and 6.
#pragma once

#include "pairing.h"

#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// The console's leave to open a session: a nonce, and the way it wants to be spoken to.
struct Leave {
    const Dialect *dialect;
    Bytes nonce;
    static Leave Ask(const Paired &p, const std::string &host, const Dialect &first, const Flag &stop);
};

class Control {
public:
    struct Sink {
        std::function<void(const std::string &)> sessionId;
        std::function<void(bool wrong)> passcode;
        // What is on the console's screen now may not be streamed, or may again.
        std::function<void(bool on)> blocked;
        std::function<void(const std::string &why)> gone;
    };

    Control(std::string host, const PortCipher &cipher, const Dialect &d, Sink sink, const Flag &stop)
        : m_host(std::move(host)), m_cipher(cipher), m_d(d), m_sink(std::move(sink)), m_stop(stop) {}
    ~Control() { Close(); }

    void Open(const Bytes &registKey);
    Bytes Opening(const Bytes &registKey, const Bytes &own);
    // 0 a PS4, 1 a PS4 Pro, 2 a PS5; -1 where it did not say.
    int Server() const { return m_server; }

    void Passcode(const std::string &digits) { Send(0x8004, ToBytes(digits)); }
    void Rest() { Send(0x50); }
    // Tells the console that nothing more comes, and waits a little for it to close its side. Gives how that went.
    std::string Close();
    // What was last heard on it, for the log.
    std::string Last(int64_t now) const;

private:
    void Read();
    void One();
    Bytes Full(size_t n);
    void Send(int type, const Bytes &body = {});

    const std::string m_host;
    const PortCipher m_cipher;
    const Dialect &m_d;
    const Sink m_sink;
    const Flag &m_stop;
    std::unique_ptr<Tcp> m_line;
    std::thread m_reader;
    Flag m_open{false}, m_closed{false};
    std::mutex m_sending;
    uint64_t m_sent = 0, m_heard = 0;
    int m_server = -1;
    std::atomic<int64_t> m_heardNs{0};
    std::atomic<uint32_t> m_last{0};   // the last message's type
    Flag m_gone{false};
    bool m_blocking = false;
};
