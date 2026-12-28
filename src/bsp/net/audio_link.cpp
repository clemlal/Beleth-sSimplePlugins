// SPDX-License-Identifier: MIT
#include "bsp/net/audio_link.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

namespace bsp {

namespace {

constexpr uint8_t kPayload = 97;  // RTP numbers from 96 on mean what the description says.
constexpr uint32_t kPacketFrames = 120, kMaxPacketFrames = 240;
constexpr size_t kRtpHeader = 12, kMaxPacket = 2048;
constexpr double kCallEvery = 1.0, kForgetAfter = 3.5, kSilentAfter = 0.5;
constexpr char kCall[] = "BELETH-LINK 1 ";

double secondsNow() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t randomNumber() {
    std::random_device device;
    return static_cast<uint32_t>(device()) | 1u;
}

void put(uint8_t* to, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) to[i] = static_cast<uint8_t>(value >> (8 * (bytes - 1 - i)));
}
uint32_t get(const uint8_t* from, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value = value << 8 | from[i];
    return value;
}

void put24(uint8_t* to, float sample) {
    const float limited = std::clamp(std::isfinite(sample) ? sample : 0.0f, -1.0f, 1.0f);
    put(to, static_cast<uint32_t>(std::lround(limited * 8388607.0f)), 3);
}
float get24(const uint8_t* from) {
    const auto value = static_cast<int32_t>(get(from, 3) << 8);
    return static_cast<float>(value >> 8) / 8388607.0f;
}

}  // namespace

// ---- Sending -------------------------------------------------------------------------------------------------------

LinkSender::LinkSender(const LinkPlace& place, double sampleRate)
    : place_(place), sampleRate_(static_cast<uint32_t>(std::lround(sampleRate))), source_(randomNumber()) {
    // Everyone who sends on this channel listens at the same place for receivers.
    socket_.bind({place.onlyThisComputer ? kLoopback : 0u, place.port()}, true);
    if (!place.onlyThisComputer) socket_.join(place.group());
    thread_ = std::thread([this] { run(); });
}

LinkSender::~LinkSender() {
    stop_ = true;
    thread_.join();
}

void LinkSender::push(const float* left, const float* right, uint32_t frames) {
    const uint64_t end = buffer_.end();
    for (uint32_t i = 0; i < frames; ++i) buffer_.write(end + i, left[i], right[i]);
    buffer_.publish(end + frames);
}

void LinkSender::run() {
    uint64_t sent = 0;
    while (!stop_) {
        // The audio thread must not wake anyone up, so this one looks for itself, every other millisecond.
        socket_.wait(receivers_ > 0 ? 0 : 50);
        const double now = secondsNow();
        answer(now);
        const uint64_t end = buffer_.end();
        if (list_.empty() || end - sent > LinkBuffer::kFrames / 2) sent = end;
        for (; end - sent >= kPacketFrames; sent += kPacketFrames) sendPacket(sent);
        if (!list_.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void LinkSender::answer(double now) {
    char data[kMaxPacket];
    NetAddress from;
    for (int size; (size = socket_.receive(data, sizeof(data) - 1, from)) >= 0;) {
        data[size] = 0;
        unsigned id = 0;
        int channel = 0;
        if (std::strncmp(data, kCall, sizeof(kCall) - 1) != 0 ||
            std::sscanf(data + sizeof(kCall) - 1, "%8x %3d", &id, &channel) != 2 || channel != place_.channel)
            continue;
        auto found = std::find_if(list_.begin(), list_.end(), [id](const Receiver& r) { return r.id == id; });
        if (found == list_.end()) {
            if (list_.size() >= 16) continue;
            list_.push_back({from, id, now});
            found = list_.end() - 1;
        }
        // Calls from this very computer arrive on two ways. The first one stays.
        if (!(found->address == from)) continue;
        found->heard = now;
        char text[320];
        const int length =
            std::snprintf(text, sizeof(text),
                          "v=0\r\no=- %u 1 IN IP4 0.0.0.0\r\ns=Beleth Network\r\nc=IN IP4 0.0.0.0\r\n"
                          "t=0 0\r\nm=audio %u RTP/AVP %d\r\na=rtpmap:%d L24/%u/2\r\na=ssrc:%u\r\n",
                          source_, static_cast<unsigned>(from.port), kPayload, kPayload, sampleRate_, source_);
        socket_.send(from, text, static_cast<size_t>(length));
    }
    std::erase_if(list_, [now](const Receiver& r) { return now - r.heard > kForgetAfter; });
    receivers_ = static_cast<int>(list_.size());
}

void LinkSender::sendPacket(uint64_t frame) {
    uint8_t data[kRtpHeader + 6 * kPacketFrames];
    data[0] = 0x80;  // Version 2.
    data[1] = kPayload;
    put(data + 2, sequence_++, 2);
    put(data + 4, static_cast<uint32_t>(frame), 4);
    put(data + 8, source_, 4);
    for (uint32_t i = 0; i < kPacketFrames; ++i) {
        float left = 0.0f, right = 0.0f;
        buffer_.read(frame + i, left, right);
        put24(data + kRtpHeader + 6 * i, left);
        put24(data + kRtpHeader + 6 * i + 3, right);
    }
    for (const Receiver& r : list_) socket_.send(r.address, data, sizeof(data));
}

// ---- Receiving -----------------------------------------------------------------------------------------------------

LinkReceiver::LinkReceiver(const LinkPlace& place) : place_(place), id_(randomNumber()) {
    socket_.bind({place.onlyThisComputer ? kLoopback : 0u, 0}, false);
    thread_ = std::thread([this] { run(); });
}

LinkReceiver::~LinkReceiver() {
    stop_ = true;
    thread_.join();
}

void LinkReceiver::run() {
    char call[64];
    const int length = std::snprintf(call, sizeof(call), "%s%08x %d\n", kCall, id_, place_.channel);
    double called = -10.0;
    uint8_t data[kMaxPacket];
    while (!stop_) {
        const double now = secondsNow();
        if (now - called >= kCallEvery) {
            called = now;
            socket_.send({kLoopback, place_.port()}, call, static_cast<size_t>(length));
            if (!place_.onlyThisComputer)
                socket_.send({place_.group(), place_.port()}, call, static_cast<size_t>(length));
        }
        socket_.wait(20);
        NetAddress from;
        for (int size; (size = socket_.receive(data, sizeof(data) - 1, from)) >= 0;) {
            data[size] = 0;
            if (size > 2 && data[0] == 'v' && data[1] == '=')
                describe(reinterpret_cast<const char*>(data), static_cast<size_t>(size), secondsNow());
            else
                packet(data, static_cast<size_t>(size), secondsNow());
        }
    }
}

// Several computers may send on one channel. The first one is heard until it falls silent.
void LinkReceiver::describe(const char* text, size_t size, double now) {
    const std::string all(text, size);
    const size_t format = all.find("a=rtpmap:97 L24/"), source = all.find("a=ssrc:");
    if (format == std::string::npos || source == std::string::npos) return;
    unsigned rate = 0, number = 0;
    if (std::sscanf(text + format, "a=rtpmap:97 L24/%6u/2", &rate) != 1 ||
        std::sscanf(text + source, "a=ssrc:%10u", &number) != 1 || rate < 8000 || rate > 384000)
        return;
    if (source_ != number && now - heard_ < kSilentAfter) return;
    if (source_ != number) started_ = false;
    source_ = number;
    rate_.store(rate, std::memory_order_relaxed);
}

void LinkReceiver::packet(const uint8_t* data, size_t size, double now) {
    if (size < kRtpHeader + 6 || data[0] != 0x80 || (data[1] & 0x7F) != kPayload || (size - kRtpHeader) % 6 != 0)
        return;
    const auto frames = static_cast<uint32_t>((size - kRtpHeader) / 6);
    if (frames > kMaxPacketFrames || source_ == 0 || get(data + 8, 4) != source_) return;
    const auto sequence = static_cast<uint16_t>(get(data + 2, 2));
    const uint32_t time = get(data + 4, 4);
    const uint64_t end = buffer_.end();

    // Where the packet belongs, counting from the end of what is there. Packets can come late, or not at all.
    int64_t offset = started_ ? static_cast<int32_t>(time - lastTime_) : 0;
    if (offset > static_cast<int64_t>(LinkBuffer::kFrames / 4)) offset = 0;  // After a long pause, just go on.
    if (offset < 0 && (-offset > static_cast<int64_t>(LinkBuffer::kFrames / 4) || static_cast<uint64_t>(-offset) > end))
        return;
    if (started_) {
        const auto missed = static_cast<int16_t>(sequence - lastSequence_ - 1);
        if (missed > 0) lost_.fetch_add(static_cast<uint32_t>(missed), std::memory_order_relaxed);
        if (missed < 0 && lost_.load(std::memory_order_relaxed) > 0) lost_.fetch_sub(1, std::memory_order_relaxed);
    }
    const uint64_t begin = static_cast<uint64_t>(static_cast<int64_t>(end) + offset);
    for (uint64_t f = end; f < begin; ++f) buffer_.write(f, 0.0f, 0.0f);
    for (uint32_t i = 0; i < frames; ++i)
        buffer_.write(begin + i, get24(data + kRtpHeader + 6 * i), get24(data + kRtpHeader + 6 * i + 3));
    heard_ = now;
    if (begin + frames <= end && started_) return;  // A late one, now in its place.
    lastTime_ = time + frames;
    lastSequence_ = sequence;
    started_ = true;
    buffer_.publish(begin + frames);
}

void LinkReceiver::pull(float* left, float* right, uint32_t frames, double sampleRate, double bufferMs) {
    std::fill_n(left, frames, 0.0f);
    std::fill_n(right, frames, 0.0f);
    const uint32_t rate = rate_.load(std::memory_order_relaxed);
    const uint64_t end = buffer_.end();
    if (rate == 0) return;
    constexpr double kEdge = SincReader::kTaps;
    const double base = static_cast<double>(rate) / sampleRate;
    const double wanted = bufferMs * 0.001 * rate + kEdge;

    if (!playing_ && static_cast<double>(end - restart_) >= wanted) {
        playing_ = true;
        ending_ = false;
        position_ = static_cast<double>(end) - wanted;
        drift_ = 0.0;
        fade_ = 0.0f;
    }
    if (playing_) {
        // No two clocks run equally fast. The amount that waits tells which one is ahead, and playing up to 0.1 %
        // faster or slower keeps it steady. That is less than two cents.
        const double extra = static_cast<double>(end) - position_ - wanted;
        drift_ += (1.0 - std::exp(-static_cast<double>(frames) / (2.0 * sampleRate))) * (extra - drift_);
        const double step = base * (1.0 + std::clamp(drift_ / (4.0 * rate), -0.001, 0.001));
        const size_t cutoff = SincReader::cutoffFor(step);
        const auto fadeStep = static_cast<float>(1.0 / (0.002 * sampleRate));
        const double fadeFrames = 0.002 * rate + kEdge + 2.0 * step;
        if (extra > wanted + 0.1 * rate) ending_ = true;  // Far behind: start again closer to the end.
        for (uint32_t i = 0; i < frames; ++i) {
            const double waiting = static_cast<double>(end) - position_;
            if (waiting < fadeFrames) ending_ = true;
            fade_ = std::clamp(fade_ + (ending_ ? -fadeStep : fadeStep), 0.0f, 1.0f);
            if ((ending_ && fade_ <= 0.0f) || waiting < kEdge) {
                playing_ = false;
                restart_ = extra > wanted ? static_cast<uint64_t>(position_) : end;
                break;
            }
            const auto whole = static_cast<uint64_t>(position_);
            float l[SincReader::kTaps], r[SincReader::kTaps];
            for (size_t n = 0; n < SincReader::kTaps; ++n)
                buffer_.read(whole + 1 + n - SincReader::kBefore, l[n], r[n]);
            reader_.read(cutoff, position_ - static_cast<double>(whole), l, r, left[i], right[i]);
            left[i] *= fade_;
            right[i] *= fade_;
            position_ += step;
        }
    }
    shownPlaying_.store(playing_, std::memory_order_relaxed);
    shownWaiting_.store(playing_ ? 1000.0 * (static_cast<double>(end) - position_) / rate : 0.0,
                        std::memory_order_relaxed);
}

}  // namespace bsp
