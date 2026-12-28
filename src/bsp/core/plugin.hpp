// SPDX-License-Identifier: MIT
// What a plugin has to provide: a parameter table, a Processor, and optionally a graph for its window.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "bsp/core/params.hpp"

namespace bsp {

class Graph;

// Audio is always stereo. Input and output may point to the same memory.
struct AudioBlock {
    const float* in[2] = {nullptr, nullptr};    // Silence for instruments.
    const float* side[2] = {nullptr, nullptr};  // Null when no sidechain is connected.
    float* out[2] = {nullptr, nullptr};
    uint32_t frames = 0;
    double tempo = 120.0;
};

// Values going from the audio thread to the window. Losing one is harmless.
class Telemetry {
public:
    static constexpr size_t kMeters = 16;
    static constexpr size_t kScopeSize = 8192;  // Power of two.

    void setMeter(size_t index, float value) { meters_[index].store(value, std::memory_order_relaxed); }
    float meter(size_t index) const { return meters_[index].load(std::memory_order_relaxed); }

    void pushScope(const float* left, const float* right, uint32_t frames) {
        uint32_t position = scopePosition_.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < frames; ++i) {
            scope_[position & (kScopeSize - 1)].store(0.5f * (left[i] + right[i]), std::memory_order_relaxed);
            ++position;
        }
        scopePosition_.store(position, std::memory_order_release);
    }
    void readScope(float* destination, size_t count) const {
        const uint32_t end = scopePosition_.load(std::memory_order_acquire);
        for (size_t i = 0; i < count; ++i)
            destination[i] = scope_[(end - count + i) & (kScopeSize - 1)].load(std::memory_order_relaxed);
    }

    void setSampleRate(double rate) { sampleRate_.store(rate, std::memory_order_relaxed); }
    double sampleRate() const { return sampleRate_.load(std::memory_order_relaxed); }

private:
    std::array<std::atomic<float>, kMeters> meters_{};
    std::array<std::atomic<float>, kScopeSize> scope_{};
    std::atomic<uint32_t> scopePosition_{0};
    std::atomic<double> sampleRate_{48000.0};
};

class Processor {
public:
    Processor(ParamStore& params, Telemetry& telemetry) : params_(params), telemetry_(telemetry) {}
    virtual ~Processor() = default;
    Processor(const Processor&) = delete;
    Processor& operator=(const Processor&) = delete;

    // Main thread, audio stopped. The only place allowed to allocate for the audio thread.
    virtual void prepare(double sampleRate, uint32_t maxFrames) = 0;
    // Clears delay lines and envelopes, keeps settings.
    virtual void reset() = 0;
    // Audio thread: no locks, no allocation, no system calls.
    virtual void process(const AudioBlock& block) = 0;

    virtual void noteOn(int /*key*/, float /*velocity*/) {}
    virtual void noteOff(int /*key*/) {}
    virtual void pitchBend(float /*semitones*/) {}

    // Latency for the current settings. Read when audio starts; the host restarts the plugin when it changes.
    virtual uint32_t latency(double /*sampleRate*/) const { return 0; }
    virtual uint32_t tail() const { return 0; }

    // Slow work (loading files...). Called on the main thread whenever wantsMainThread() returned true.
    virtual bool wantsMainThread() const { return false; }
    virtual void runOnMainThread() {}

protected:
    ParamStore& params_;
    Telemetry& telemetry_;
};

struct PluginInfo {
    std::string id;  // Stable forever.
    std::string name;
    std::string description;
    bool instrument = false;
    bool sidechain = false;
    std::vector<const char*> features;  // CLAP feature strings.
    std::vector<ParamInfo> params;
    std::function<std::unique_ptr<Processor>(ParamStore&, Telemetry&)> createProcessor;
    std::function<std::unique_ptr<Graph>()> createGraph;  // Optional.
    int columns = 1;
    // Optional button that loads a file; its path is stored under this text key.
    std::string fileKey;
    std::string fileLabel;
};

}  // namespace bsp
