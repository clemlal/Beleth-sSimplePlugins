// SPDX-License-Identifier: MIT
// The little we need from the network, the same on every system. IPv4 only.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bsp {

struct NetAddress {
    uint32_t ip = 0;  // 127.0.0.1 is 0x7F000001.
    uint16_t port = 0;
    bool operator==(const NetAddress&) const = default;
};
constexpr uint32_t kLoopback = 0x7F000001;

// Never blocks, except in wait().
class UdpSocket {
public:
    UdpSocket();
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    bool isOpen() const { return handle_ != kNone; }
    // Port 0 picks a free one. A shared port can be used by several programs at once.
    bool bind(NetAddress address, bool shared);
    // Receives what is sent to a group of computers.
    bool join(uint32_t group);
    bool send(NetAddress to, const void* data, size_t size);
    // The size of the packet, or -1 when there is none.
    int receive(void* data, size_t capacity, NetAddress& from);
    // Waits until something arrives or the time is over.
    void wait(int milliseconds);

private:
    static constexpr intptr_t kNone = -1;
    intptr_t handle_ = kNone;
};

}  // namespace bsp
