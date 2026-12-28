// SPDX-License-Identifier: MIT
// Runs a plugin's processor without a host.
#pragma once

#include <memory>
#include <random>
#include <string>
#include <vector>

#include "bsp/core/presets.hpp"
#include "bsp/dsp/denormals.hpp"
#include "bsp/dsp/fft.hpp"
#include "bsp/dsp/filters.hpp"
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
BELETH_DECLARE(notes)
BELETH_DECLARE(velocity)
BELETH_DECLARE(chord)
BELETH_DECLARE(arp)
BELETH_DECLARE(note_echo)
BELETH_DECLARE(steps)
BELETH_DECLARE(control)
BELETH_DECLARE(monitor)
BELETH_DECLARE(chorus)
BELETH_DECLARE(phaser)
BELETH_DECLARE(tremolo)
BELETH_DECLARE(saturator)
BELETH_DECLARE(transient)
BELETH_DECLARE(tone)
BELETH_DECLARE(meter)
BELETH_DECLARE(pitch)
BELETH_DECLARE(spectral)
BELETH_DECLARE(tune)
BELETH_DECLARE(vocoder)
BELETH_DECLARE(sampler)
BELETH_DECLARE(drums)
BELETH_DECLARE(trigger)
BELETH_DECLARE(surround)
BELETH_DECLARE(network)

namespace bsp::testing {

inline std::vector<const PluginInfo*> allPlugins() {
    return {&trim::info(),    &gate::info(),      &echo::info(),      &compressor::info(), &limiter::info(),
            &eq::info(),      &reverb::info(),    &multiband::info(), &synth::info(),      &convolver::info(),
            &notes::info(),   &velocity::info(),  &chord::info(),     &arp::info(),        &note_echo::info(),
            &steps::info(),   &control::info(),   &monitor::info(),   &chorus::info(),     &phaser::info(),
            &tremolo::info(), &saturator::info(), &transient::info(), &tone::info(),       &meter::info(),
            &pitch::info(),   &spectral::info(),  &tune::info(),      &vocoder::info(),    &sampler::info(),
            &drums::info(),   &trigger::info(),   &surround::info(),  &network::info()};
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
        processor->setMidiOut(&midiOut);
    }
    void set(const std::string& key, double value) {
        const int index = params.indexOf(key);
        if (index < 0) {
            std::printf("unknown parameter %s\n", key.c_str());
            std::abort();
        }
        params.set(params.info(static_cast<size_t>(index)).id, value);
    }
    void load(const std::string& preset) {
        PresetBank bank(info_, params, "");
        for (size_t i = 0; i < bank.entries().size(); ++i)
            if (bank.entries()[i].name == preset && bank.load(i)) return;
        std::printf("unknown preset %s\n", preset.c_str());
        std::abort();
    }
    void start() {
        processor->prepare(rate, kMaxBlock);
        for (std::vector<float>& channel : more) channel.assign(kMaxBlock, 0.0f);
        processor->reset();
    }
    // The outputs of a surround layout beyond left and right.
    void addOutputs(AudioBlock& block, uint32_t at) {
        for (size_t c = 2; c < AudioBlock::kMaxOutputs; ++c) {
            if (more[c].size() < at + block.frames) more[c].resize(at + block.frames);
            block.out[c] = more[c].data() + at;
        }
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
            addOutputs(block, wholeOutputs ? static_cast<uint32_t>(at) : 0);
            midiOut.clear();
            processor->process(block);
        }
    }

    // One moment in time, in samples since the start.
    struct Moment {
        int64_t time;
        MidiMessage message;
    };
    // Plays MIDI through the plugin like a host would, splitting blocks at every message, and returns what comes out.
    std::vector<Moment> play(const std::vector<Moment>& in, int64_t frames, uint32_t blockSize = 256) {
        std::vector<Moment> out;
        std::vector<float> silence(blockSize), left(blockSize), right(blockSize);
        size_t next = 0;
        const int64_t end = clock + frames;
        for (; clock < end;) {
            const auto size = static_cast<uint32_t>(std::min<int64_t>(blockSize, end - clock));
            midiOut.clear();
            for (uint32_t at = 0; at < size;) {
                midiOut.setOrigin(at);
                for (; next < in.size() && in[next].time <= clock + at; ++next) processor->midi(in[next].message);
                const int64_t until = next < in.size() ? in[next].time - clock : size;
                AudioBlock block;
                block.frames = static_cast<uint32_t>(std::min<int64_t>(size, until)) - at;
                block.in[0] = block.in[1] = silence.data();
                block.out[0] = left.data();
                block.out[1] = right.data();
                addOutputs(block, 0);
                block.tempo = tempo;
                block.playing = playing;
                block.beat = songStart + static_cast<double>(clock + at) * tempo / 60.0 / rate;
                processor->process(block);
                at += block.frames;
            }
            for (const MidiOut::Event& e : midiOut) out.push_back({clock + e.frame, e.message});
            clock += size;
        }
        return out;
    }
    const PluginInfo& info_;
    ParamStore params;
    Telemetry telemetry;
    std::unique_ptr<Processor> processor;
    double rate, tempo = 120.0;
    MidiOut midiOut;
    int64_t clock = 0;
    bool playing = false;
    double songStart = 0.0;
    std::array<std::vector<float>, AudioBlock::kMaxOutputs> more;
    bool wholeOutputs = false;  // Keeps everything in `more`, not only the last block. Allocates while running.
    static constexpr uint32_t kMaxBlock = 4096;
};

// The same numbers everywhere. std::mt19937 alone returns them as 64-bit integers on Linux.
class Random {
public:
    using result_type = uint32_t;
    explicit Random(uint32_t seed) : engine_(seed) {}
    static constexpr uint32_t min() { return 0; }
    static constexpr uint32_t max() { return 0xFFFFFFFFu; }
    uint32_t operator()() { return static_cast<uint32_t>(engine_()); }

private:
    std::mt19937 engine_;
};

inline Stereo noise(size_t frames, float amplitude, unsigned seed = 1) {
    Random random(seed);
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

// Pink noise, which has the average spectrum of music and speech, getting louder and softer like words or notes do.
inline Stereo programme(size_t frames, double averageDb, double perSecond, double depthDb) {
    Stereo s = noise(frames, 1.0f, 3);
    for (std::vector<float>* channel : {&s.left, &s.right}) {
        // Paul Kellet's three-pole pink filter, within 0.5 dB above 20 Hz.
        double a = 0.0, b = 0.0, c = 0.0, sum = 0.0;
        for (size_t i = 0; i < frames; ++i) {
            const auto white = static_cast<double>((*channel)[i]);
            a = 0.99765 * a + white * 0.0990460;
            b = 0.96300 * b + white * 0.2965164;
            c = 0.57000 * c + white * 1.0526913;
            const double swing = std::sin(2.0 * kPi * perSecond * static_cast<double>(i) / 48000.0);
            const double value = (a + b + c + white * 0.1848) * std::pow(10.0, 0.5 * depthDb * (swing - 1.0) / 20.0);
            (*channel)[i] = static_cast<float>(value);
            sum += value * value;
        }
        const double gain = std::pow(10.0, averageDb / 20.0) / std::sqrt(sum / static_cast<double>(frames));
        for (float& v : *channel) v *= static_cast<float>(gain);
    }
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

// Average spectrum of a long signal, for noise.
class FftBands {
public:
    explicit FftBands(const std::vector<float>& x) : power_(kSize / 2 + 1) {
        RealFft fft(kSize);
        std::vector<float> frame(kSize), re(fft.bins()), im(fft.bins());
        for (size_t at = 0; at + kSize <= x.size(); at += kSize / 2) {
            for (uint32_t i = 0; i < kSize; ++i)
                frame[i] = x[at + i] * static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / kSize));
            fft.forward(frame.data(), re.data(), im.data());
            for (size_t k = 0; k < power_.size(); ++k) power_[k] += static_cast<double>(re[k] * re[k] + im[k] * im[k]);
        }
    }
    // Energy between two frequencies, on a scale without a fixed zero.
    double bandDb(double low, double high, double rate = 48000.0) const {
        double sum = 1e-20;
        for (size_t k = 0; k < power_.size(); ++k) {
            const double hz = static_cast<double>(k) * rate / kSize;
            if (hz >= low && hz < high) sum += power_[k];
        }
        return 10.0 * std::log10(sum);
    }
    double octaveDb(double hz) const { return bandDb(hz / std::sqrt(2.0), hz * std::sqrt(2.0)); }

private:
    static constexpr uint32_t kSize = 16384;
    std::vector<double> power_;
};

}  // namespace bsp::testing
