//
// Sockets that can be given up at any moment: every wait looks at a flag.
#pragma once

#include "bytes.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>

using Flag = std::atomic<bool>;
inline const Flag kNever{false};

struct TimedOut : Broken { using Broken::Broken; };
struct Refused : Broken { using Broken::Broken; };       // nobody listens there

sockaddr_in AddressOf(const std::string &host, int port);   // throws Broken
std::string TextOf(const in_addr &a);

class Socket {
public:
    Socket(int type, int protocol);
    ~Socket() { if (s != INVALID_SOCKET) closesocket(s); }
    Socket(Socket &&o) noexcept : s(o.s) { o.s = INVALID_SOCKET; }
    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;

    std::string LocalAddress() const;
    SOCKET s;
};

// One TCP connection. Receive and Send may be on two threads.
class Tcp : public Socket {
public:
    // Throws Refused, TimedOut or Broken; Broken once `stop` is set.
    Tcp(const std::string &host, int port, int64_t waitMs, const Flag &stop);

    void Send(const Bytes &m);
    // As much as is there, up to `most`; 0 = closed by the other side. waitMs < 0: for as long as it takes.
    size_t Receive(uint8_t *to, size_t most, int64_t waitMs);
    // From any thread: whoever waits is let go.
    void Stop() { m_stopped = true; }
    // Nothing more goes out; what still comes is passed over. Whether the other side closed as well within that time.
    bool Finish(int64_t waitMs);

private:
    void Wait(bool toRead, int64_t waitMs);
    const Flag &m_stop;
    Flag m_stopped{false};
};

class Udp : public Socket {
public:
    explicit Udp(in_addr from = {});

    void Connect(const std::string &host, int port);
    void Send(const uint8_t *m, size_t n);
    void SendTo(const sockaddr_in &to, const Bytes &m);   // what cannot be sent is passed over
    // The datagram's length, or -1 where none came in time. Throws Refused where nobody listens.
    int Receive(uint8_t *to, size_t most, int64_t waitMs, sockaddr_in *from = nullptr);

    void DoNotCut();       // datagrams are not to be cut up on their way
    void Broadcast();
    void Room(int bytes);  // for what waits to be received
};
