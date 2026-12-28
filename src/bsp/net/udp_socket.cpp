// SPDX-License-Identifier: MIT
#include "bsp/net/udp_socket.hpp"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#if !defined(SIO_UDP_CONNRESET)
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <thread>

namespace bsp {

namespace {

#if defined(_WIN32)
using Native = SOCKET;
using Length = int;
struct Winsock {
    Winsock() {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
    }
    ~Winsock() { WSACleanup(); }
};
#else
using Native = int;
using Length = socklen_t;
#endif

Native native(intptr_t handle) { return static_cast<Native>(handle); }

sockaddr_in toNative(NetAddress a) {
    sockaddr_in s = {};
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = htonl(a.ip);
    s.sin_port = htons(a.port);
    return s;
}

template <typename Value>
bool setOption(intptr_t handle, int group, int name, Value value) {
    return ::setsockopt(native(handle), group, name, reinterpret_cast<const char*>(&value), sizeof(value)) == 0;
}

}  // namespace

UdpSocket::UdpSocket() {
#if defined(_WIN32)
    static const Winsock winsock;
    handle_ = static_cast<intptr_t>(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    unsigned long on = 1;
    if (isOpen()) {
        ::ioctlsocket(native(handle_), FIONBIO, &on);
        // Otherwise every packet to somebody who has left comes back as an error, in the way of what others send.
        BOOL report = FALSE;
        DWORD size = 0;
        ::WSAIoctl(native(handle_), SIO_UDP_CONNRESET, &report, sizeof(report), nullptr, 0, &size, nullptr, nullptr);
    }
#else
    handle_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (isOpen()) {
        ::fcntl(native(handle_), F_SETFL, ::fcntl(native(handle_), F_GETFL) | O_NONBLOCK);
        ::fcntl(native(handle_), F_SETFD, FD_CLOEXEC);
    }
#endif
    // Nothing we send may pass a router: audio stays in the local network, whoever asks for it. Groups also reach other
    // programs on this computer.
    setOption(handle_, IPPROTO_IP, IP_TTL, 1);
#if defined(_WIN32)
    setOption(handle_, IPPROTO_IP, IP_MULTICAST_TTL, DWORD{1});
    setOption(handle_, IPPROTO_IP, IP_MULTICAST_LOOP, DWORD{1});
#else
    setOption(handle_, IPPROTO_IP, IP_MULTICAST_TTL, static_cast<unsigned char>(1));
    setOption(handle_, IPPROTO_IP, IP_MULTICAST_LOOP, static_cast<unsigned char>(1));
#endif
}

UdpSocket::~UdpSocket() {
    if (!isOpen()) return;
#if defined(_WIN32)
    ::closesocket(native(handle_));
#else
    ::close(native(handle_));
#endif
}

bool UdpSocket::bind(NetAddress address, bool shared) {
    if (shared) {
        setOption(handle_, SOL_SOCKET, SO_REUSEADDR, 1);
#if defined(SO_REUSEPORT)
        setOption(handle_, SOL_SOCKET, SO_REUSEPORT, 1);
#endif
    }
    const sockaddr_in s = toNative(address);
    return ::bind(native(handle_), reinterpret_cast<const sockaddr*>(&s), sizeof(s)) == 0;
}

bool UdpSocket::join(uint32_t group) {
    ip_mreq request = {};
    request.imr_multiaddr.s_addr = htonl(group);
    request.imr_interface.s_addr = htonl(INADDR_ANY);
    return setOption(handle_, IPPROTO_IP, IP_ADD_MEMBERSHIP, request);
}

bool UdpSocket::send(NetAddress to, const void* data, size_t size) {
    const sockaddr_in s = toNative(to);
    return ::sendto(native(handle_), static_cast<const char*>(data), static_cast<Length>(size), 0,
                    reinterpret_cast<const sockaddr*>(&s), sizeof(s)) == static_cast<int>(size);
}

int UdpSocket::receive(void* data, size_t capacity, NetAddress& from) {
    sockaddr_in s = {};
    Length length = sizeof(s);
    const auto got = ::recvfrom(native(handle_), static_cast<char*>(data), static_cast<Length>(capacity), 0,
                                reinterpret_cast<sockaddr*>(&s), &length);
    from = {ntohl(s.sin_addr.s_addr), ntohs(s.sin_port)};
    return static_cast<int>(got);
}

void UdpSocket::wait(int milliseconds) {
#if defined(_WIN32)
    WSAPOLLFD request = {native(handle_), POLLRDNORM, 0};
    const int result = ::WSAPoll(&request, 1, milliseconds);
#else
    pollfd request = {native(handle_), POLLIN, 0};
    const int result = ::poll(&request, 1, milliseconds);
#endif
    // Without a working socket, still take the time, so that no caller spins.
    if (result < 0 || (request.revents != 0 && (request.revents & (POLLERR | POLLNVAL)) != 0))
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(milliseconds, 20)));
}

}  // namespace bsp
