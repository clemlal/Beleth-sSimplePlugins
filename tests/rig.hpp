// SPDX-License-Identifier: MIT
// Runs a plugin's processor without a host.
#pragma once

#include <memory>
#include <random>
#include <string>
#include <vector>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/denormals.hpp"
#include "bsp/dsp/math.hpp"

#define BELETH_DECLARE(name)  \
    namespace bsp::name {     \
    const PluginInfo& info(); \
    }
BELETH_DECLARE(trim)
BELETH_DECLARE(gate)
BELETH_DECLARE(echo)
BELETH_DECLARE(compressor)
BELETH_DECLARE(limiter)
BELETH_DECLARE(eq)
BELETH_DECLARE(reverb)
BELETH_DECLARE(multiband)
BELETH_DECLARE(synth)
BELETH_DECLARE(convolver)

namespace bsp::testing {

inline std::vector<const PluginInfo*> allPlugins() {
    return {&trim::info(), &gate::info(),   &echo::info(),      &compressor::info(), &limiter::info(),
            &eq::info(),   &reverb::info(), &multiband::info(), &synth::info(),      &convolver::info()};
}

struct Stereo {
    std::vector<float> left, right;
    explicit Stereo(size_t frames = 0) : left(frames), right(frames) {}
    size_t size() const { return left.size(); }
};

class Rig {
public:
    explicit Rig(const PluginInfo& info, double sampleRate = 48000.0)
        : info_(info), params(info.params), rate(sampleRate) {
        processor = info.createProcessor(params, telemetry);
    }
    void set(const std::string& key, double value) {
        const int index = params.indexOf(key);
        if (index < 0) {
            std::printf("unknown parameter %s\n", key.c_str());
            std::abort();
        }
        params.set(params.info(static_cast<size_t>(index)).id, value);
    }
    void start() {
        processor->prepare(rate, kMaxBlock);
        processor->reset();
    }
    // Processes in place, like most hosts do.
    void run(Stereo& audio, uint32_t blockSize = 256, const Stereo* side = nullptr) {
        const ScopedFlushDenormals noDenormals;
        for (size_t at = 0; at < audio.size(); at += blockSize) {
            AudioBlock block;
            block.frames = static_cast<uint32_t>(std::min<size_t>(blockSize, audio.size() - at));
            block.in[0] = block.out[0] = audio.left.data() + at;
            block.in[1] = block.out[1] = audio.right.data() + at;
            if (side != nullptr) {
                block.side[0] = side->left.data() + at;
                block.side[1] = side->right.data() + at;
            }
            block.tempo = tempo;
            processor->process(block);
        }
    }
    const PluginInfo& info_;
    ParamStore params;
    Telemetry telemetry;
    std::unique_ptr<Processor> processor;
    double rate, tempo = 120.0;
    static constexpr uint32_t kMaxBlock = 4096;
};

inline Stereo noise(size_t frames, float amplitude, unsigned seed = 1) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> sample(-amplitude, amplitude);
    Stereo s(frames);
    for (size_t i = 0; i < frames; ++i) {
        s.left[i] = sample(random);
        s.right[i] = sample(random);
    }
    return s;
}

inline Stereo sine(size_t frames, double hz, float amplitude, double rate = 48000.0) {
    Stereo s(frames);
    for (size_t i = 0; i < frames; ++i)
        s.left[i] = s.right[i] =
            amplitude * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(i) / rate));
    return s;
}

inline Stereo impulse(size_t frames) {
    Stereo s(frames);
    s.left[0] = s.right[0] = 1.0f;
    return s;
}

inline float peak(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
    float p = 0.0f;
    for (size_t i = from; i < std::min(to, x.size()); ++i) p = std::max(p, std::fabs(x[i]));
    return p;
}

inline double rmsDb(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
    double sum = 0.0;
    to = std::min(to, x.size());
    for (size_t i = from; i < to; ++i) sum += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return 10.0 * std::log10(sum / static_cast<double>(to - from) + 1e-20);
}

// Level in dB of one frequency in a signal, relative to a full-scale sine. Uses whole periods only.
inline double toneDb(const std::vector<float>& x, double hz, double rate, size_t from = 0) {
    const auto periods = std::floor(static_cast<double>(x.size() - from) * hz / rate);
    const auto frames = static_cast<size_t>(periods * rate / hz);
    double re = 0.0, im = 0.0, weight = 0.0;
    for (size_t i = 0; i < frames; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(frames));
        const double angle = 2.0 * kPi * hz * static_cast<double>(i) / rate;
        re += w * static_cast<double>(x[from + i]) * std::cos(angle);
        im += w * static_cast<double>(x[from + i]) * std::sin(angle);
        weight += w;
    }
    return 20.0 * std::log10(2.0 * std::hypot(re, im) / weight + 1e-12);
}

}  // namespace bsp::testing
