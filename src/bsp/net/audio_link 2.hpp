// SPDX-License-Identifier: MIT
// Stereo audio between computers on a local network, without any setup.
//
// A receiver calls out once a second, to a multicast group that belongs to its channel. Senders on that channel answer
// it directly, so audio only goes to computers that asked for it. What they send is standard: a session description
// (SDP, RFC 8866) and RTP packets (RFC 3550) with 24-bit linear audio (RFC 3190). See docs/network.md.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "bsp/dsp/sinc.hpp"
#include "bsp/net/udp_socket.hpp"

namespace bsp {

// Where a link looks for others. Tests stay on this computer.
struct LinkPlace {
    int channel = 1;
    bool onlyThisComputer = false;

    // Addresses for use inside an organisation (RFC 2365).
    uint32_t group() const { return 0xEFFF4200u + static_cast<uint32_t>(channel); }  // 239.255.66.x
    uint16_t port() const { return static_cast<uint16_t>(41200 + channel); }
};

// Audio on its way between the audio thread and the network thread. Positions only ever grow.
class LinkBuffer {
public:
    static constexpr uint64_t kFrames = 1u << 17;
    void write(uint64_t frame, float left, float right) {
        samples_[2 * (frame & (kFrames - 1))].store(left, std::memory_order_relaxed);
        samples_[2 * (frame & (kFrames - 1)) + 1].store(right, std::memory_order_relaxed);
    }
    void read(uint64_t frame, float& left, float& right) const {
        left = samples_[2 * (frame & (kFrames - 1))].load(std::memory_order_relaxed);
        right = samples_[2 * (frame & (kFrames - 1)) + 1].load(std::memory_order_relaxed);
    }
    void publish(uint64_t end) { end_.store(end, std::memory_order_release); }
    uint64_t end() const { return end_.load(std::memory_order_acquire); }

private:
    std::vector<std::atomic<float>> samples_ = std::vector<std::atomic<float>>(2 * kFrames);
    std::atomic<uint64_t> end_{0};
};

class LinkSender {
public:
    LinkSender(const LinkPlace& place, double sampleRate);
    ~LinkSender();

    // Audio thread.
    void push(const float* left, const float* right, uint32_t frames);
    // Any thread.
    int receivers() const { return receivers_.load(std::memory_order_relaxed); }

private:
    struct Receiver {
        NetAddress address;
        uint32_t id = 0;
        double heard = 0.0;
    };
    void run();
    void answer(double now);
    void sendPacket(uint64_t frame);

    LinkPlace place_;
    uint32_t sampleRate_, source_;
    uint16_t sequence_ = 0;
    LinkBuffer buffer_;
    UdpSocket socket_;
    std::vector<Receiver> list_;
    std::atomic<int> receivers_{0};
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

class LinkReceiver {
public:
    explicit LinkReceiver(const LinkPlace& place);
    ~LinkReceiver();

    // Audio thread. Adds nothing and leaves silence when there is no sender.
    void pull(float* left, float* right, uint32_t frames, double sampleRate, double bufferMs);
    // Any thread.
    bool playing() const { return shownPlaying_.load(std::memory_order_relaxed); }
    double waitingMs() const { return shownWaiting_.load(std::memory_order_relaxed); }
    uint32_t senderRate() const { return rate_.load(std::memory_order_relaxed); }
    uint32_t lostPackets() const { return lost_.load(std::memory_order_relaxed); }

private:
    void run();
    void describe(const char* text, size_t size, double now);
    void packet(const uint8_t* data, size_t size, double now);

    LinkPlace place_;
    uint32_t id_;
    UdpSocket socket_;
    LinkBuffer buffer_;
    std::atomic<uint32_t> rate_{0}, lost_{0};
    std::atomic<bool> stop_{false};

    // Network thread.
    uint32_t source_ = 0, lastTime_ = 0;
    uint16_t lastSequence_ = 0;
    bool started_ = false;
    double heard_ = -10.0;

    // Audio thread.
    const SincReader& reader_ = SincReader::get();
    bool playing_ = false, ending_ = false;
    uint64_t restart_ = 0;
    double position_ = 0.0, drift_ = 0.0;
    float fade_ = 0.0f;
    std::atomic<bool> shownPlaying_{false};
    std::atomic<double> shownWaiting_{0.0};
    std::thread thread_;
};

}  // namespace bsp
