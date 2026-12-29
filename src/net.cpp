#include "net.h"

#include <mswsock.h>

#include <algorithm>

#pragma comment(lib, "ws2_32.lib")

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

namespace {

constexpr int64_t kLookMs = 50;   // how often a wait looks at its flag

std::string Failure(const char *what, int code = WSAGetLastError()) { return std::string(what) + ", error " + std::to_string(code); }

} // namespace

sockaddr_in AddressOf(const std::string &host, int port) {
    addrinfo wanted = {}, *found = nullptr;
    wanted.ai_family = AF_INET;
    if (getaddrinfo(host.c_str(), nullptr, &wanted, &found) != 0 || !found)
        throw Broken("not an address");
    sockaddr_in a = *reinterpret_cast<sockaddr_in *>(found->ai_addr);
    freeaddrinfo(found);
#ifdef BRIDGE_THIS_PC_ONLY
    // A build for tests, which must not reach a console at home.
    if (ntohl(a.sin_addr.s_addr) >> 24 != 127)
        throw Broken("not on this PC");
#endif
    a.sin_port = htons(static_cast<u_short>(port));
    return a;
}

std::string TextOf(const in_addr &a) {
    char text[INET_ADDRSTRLEN] = "";
    inet_ntop(AF_INET, &a, text, sizeof(text));
    return text;
}

Socket::Socket(int type, int protocol) : s(socket(AF_INET, type, protocol)) {
    if (s == INVALID_SOCKET)
        throw Broken(Failure("no socket"));
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}

std::string Socket::LocalAddress() const {
    sockaddr_in a = {};
    int n = sizeof(a);
    getsockname(s, reinterpret_cast<sockaddr *>(&a), &n);
    return TextOf(a.sin_addr);
}

// ── TCP ─────────────────────────────────────────────────────────────────────

Tcp::Tcp(const std::string &host, int port, int64_t waitMs, const Flag &stop) : Socket(SOCK_STREAM, IPPROTO_TCP), m_stop(stop) {
    const BOOL on = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&on), sizeof(on));
    const sockaddr_in to = AddressOf(host, port);
    if (connect(s, reinterpret_cast<const sockaddr *>(&to), sizeof(to)) == 0)
        return;
    if (WSAGetLastError() != WSAEWOULDBLOCK)
        throw Broken(Failure("no connection"));
    Wait(false, waitMs);
}

void Tcp::Wait(bool toRead, int64_t waitMs) {
    const int64_t end = NowNs() + waitMs * kMs;
    for (;;) {
        if (m_stop || m_stopped)
            throw Broken("given up");
        int64_t ms = kLookMs;
        if (waitMs >= 0)
            ms = std::clamp<int64_t>((end - NowNs()) / kMs, 0, kLookMs);
        fd_set ready, failed;
        FD_ZERO(&ready);
        FD_ZERO(&failed);
        FD_SET(s, &ready);
        FD_SET(s, &failed);
        const timeval t = {0, static_cast<long>(ms * 1000)};
        if (select(0, toRead ? &ready : nullptr, toRead ? nullptr : &ready, &failed, &t) > 0) {
            if (!FD_ISSET(s, &failed))
                return;
            // (a connection that was not made is told of here)
            int why = 0, n = sizeof(why);
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&why), &n);
            if (why == WSAECONNREFUSED)
                throw Refused("nobody listens there");
            if (why == WSAETIMEDOUT)
                throw TimedOut("no answer");
            throw Broken(Failure("no connection", why));
        }
        if (waitMs >= 0 && NowNs() >= end)
            throw TimedOut("no answer in time");
    }
}

void Tcp::Send(const Bytes &m) {
    size_t at = 0;
    while (at < m.size()) {
        const int n = send(s, reinterpret_cast<const char *>(m.data() + at), static_cast<int>(m.size() - at), 0);
        if (n > 0)
            at += n;
        else if (WSAGetLastError() == WSAEWOULDBLOCK)
            Wait(false, 5000);
        else
            throw Broken(Failure("cannot send"));
    }
}

size_t Tcp::Receive(uint8_t *to, size_t most, int64_t waitMs) {
    for (;;) {
        const int n = recv(s, reinterpret_cast<char *>(to), static_cast<int>(most), 0);
        if (n >= 0)
            return static_cast<size_t>(n);
        if (WSAGetLastError() != WSAEWOULDBLOCK)
            throw Broken(Failure("the connection broke"));
        Wait(true, waitMs);
    }
}

bool Tcp::Finish(int64_t waitMs) {
    shutdown(s, SD_SEND);
    uint8_t b[1024];
    for (const int64_t end = NowNs() + waitMs * kMs; NowNs() < end; Sleep(2)) {
        int n;
        while ((n = recv(s, reinterpret_cast<char *>(b), sizeof(b), 0)) > 0) {}
        if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
            return true;
    }
    return false;
}

// ── UDP ─────────────────────────────────────────────────────────────────────

Udp::Udp(in_addr from) : Socket(SOCK_DGRAM, IPPROTO_UDP) {
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr = from;
    if (bind(s, reinterpret_cast<const sockaddr *>(&a), sizeof(a)) != 0)
        throw Broken(Failure("no port"));
}

void Udp::Connect(const std::string &host, int port) {
    const sockaddr_in to = AddressOf(host, port);
    if (connect(s, reinterpret_cast<const sockaddr *>(&to), sizeof(to)) != 0)
        throw Broken(Failure("no way there"));
}

void Udp::Send(const uint8_t *m, size_t n) {
    if (send(s, reinterpret_cast<const char *>(m), static_cast<int>(n), 0) < 0)
        throw Broken(Failure("cannot send"));
}

void Udp::SendTo(const sockaddr_in &to, const Bytes &m) {
    sendto(s, reinterpret_cast<const char *>(m.data()), static_cast<int>(m.size()), 0, reinterpret_cast<const sockaddr *>(&to), sizeof(to));
}

int Udp::Receive(uint8_t *to, size_t most, int64_t waitMs, sockaddr_in *from) {
    const int64_t end = NowNs() + waitMs * kMs;
    for (;;) {
        sockaddr_in who = {};
        int size = sizeof(who);
        const int n = recvfrom(s, reinterpret_cast<char *>(to), static_cast<int>(most), 0, reinterpret_cast<sockaddr *>(&who), &size);
        if (n >= 0) {
            if (from)
                *from = who;
            return n;
        }
        const int why = WSAGetLastError();
        if (why == WSAECONNRESET || why == WSAENETRESET)
            throw Refused("nobody listens there");
        if (why != WSAEWOULDBLOCK && why != WSAEMSGSIZE)
            throw Broken(Failure("cannot receive", why));
        const int64_t us = std::max<int64_t>((end - NowNs()) / 1000, 0);
        if (us == 0)
            return -1;
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(s, &ready);
        const timeval t = {static_cast<long>(us / 1'000'000), static_cast<long>(us % 1'000'000)};
        select(0, &ready, nullptr, nullptr, &t);
    }
}

void Udp::DoNotCut() {
    const DWORD on = 1;
    setsockopt(s, IPPROTO_IP, IP_DONTFRAGMENT, reinterpret_cast<const char *>(&on), sizeof(on));
}

void Udp::Broadcast() {
    const BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&on), sizeof(on));
    // (an address among those asked where nobody listens must not end the listening)
    BOOL off = FALSE;
    DWORD n = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &n, nullptr, nullptr);
}

void Udp::Room(int bytes) { setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&bytes), sizeof(bytes)); }
