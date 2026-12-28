// SPDX-License-Identifier: MIT
// Brickwall limiter: nothing above the ceiling comes out.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/dynamics.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::limiter {

namespace {

enum Id : uint32_t { kGain = 1, kCeiling, kRelease, kLookahead, kTruePeak };
constexpr double kLookaheadMs[] = {0.5, 1.0, 2.0, 5.0};

class LimiterProcessor final : public Processor {
public:
    using Processor::Processor;

    uint32_t latency(double sampleRate) const override {
        return window(sampleRate) - 1 + (params_.on(kTruePeak) ? TruePeakDetector::kDelay : 0);
    }

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        truePeak_ = params_.on(kTruePeak);
        lookahead_.prepare(latency(sampleRate));
        gain_.prepare(window(sampleRate));
        drive_.prepare(sampleRate);
    }

    void reset() override {
        lookahead_.reset();
        gain_.reset();
        for (TruePeakDetector& d : detectors_) d.reset();
        drive_.setTarget(params_.gain(kGain));
        drive_.snap();
    }

    void process(const AudioBlock& block) override {
        const float ceiling = params_.gain(kCeiling);
        drive_.setTarget(params_.gain(kGain));
        gain_.setRelease(smoothingCoefficient(params_.get(kRelease), sampleRate_));
        float loudest = 0.0f, lowestGain = 1.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float drive = drive_.next();
            float left = block.in[0][i] * drive, right = block.in[1][i] * drive;
            const float peak = truePeak_ ? std::max(detectors_[0].process(left), detectors_[1].process(right))
                                         : std::max(std::fabs(left), std::fabs(right));
            const float gain = gain_.process(peak > ceiling ? ceiling / peak : 1.0f);
            lookahead_.process(left, right);
            // The gain alone keeps the promise; the clamp only removes floating point rounding.
            block.out[0][i] = std::clamp(left * gain, -ceiling, ceiling);
            block.out[1][i] = std::clamp(right * gain, -ceiling, ceiling);
            loudest = std::max(loudest, peak);
            lowestGain = std::min(lowestGain, gain);
        }
        telemetry_.setMeter(0, gainToDb(loudest));
        telemetry_.setMeter(1, gainToDb(lowestGain));
    }

private:
    uint32_t window(double sampleRate) const {
        return std::max(2u, msToSamples(kLookaheadMs[params_.geti(kLookahead)], sampleRate));
    }

    double sampleRate_ = 48000.0;
    bool truePeak_ = false;
    LookaheadDelay lookahead_;
    LookaheadGain gain_;
    TruePeakDetector detectors_[2];
    Smoothed drive_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.limiter";
        p.name = "Beleth Limiter";
        p.description = "Transparent brickwall limiter with optional true peak detection";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_LIMITER, CLAP_PLUGIN_FEATURE_MASTERING};
        p.params = {
            decibels(kGain, "gain", "Input gain", -12.0, 36.0, 0.0),
            decibels(kCeiling, "ceiling", "Ceiling", -36.0, 0.0, -0.3),
            milliseconds(kRelease, "release", "Release", 1.0, 2000.0, 80.0),
            choice(kLookahead, "lookahead", "Lookahead", {"0.5 ms", "1 ms", "2 ms", "5 ms"}, 1),
            toggle(kTruePeak, "true_peak", "True peak", false),
        };
        // True peak is on wherever the result gets encoded, because lossy codecs and converters rebuild the wave
        // between samples. -1 dBTP is the maximum of EBU R 128; louder masters overshoot more in codecs, hence -2.
        p.presets = {
            {"Streaming master",
             "-1 dB true peak, the usual limit for music services",
             {{"gain", 3}, {"ceiling", -1}, {"release", 100}, {"lookahead", "2 ms"}, {"true_peak", true}}},
            {"Loud master",
             "More gain, and room for lossy encoding to overshoot",
             {{"gain", 7}, {"ceiling", -2}, {"release", 60}, {"lookahead", "5 ms"}, {"true_peak", true}}},
            {"Drum peaks",
             "Shaves short peaks and recovers before the next hit",
             {{"gain", 4}, {"ceiling", -3}, {"release", 15}, {"lookahead", "0.5 ms"}}},
            {"Safety net",
             "Does nothing until something goes wrong",
             {{"ceiling", -1}, {"release", 200}, {"lookahead", "1 ms"}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<LimiterProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<HistoryGraph>(static_cast<int>(kCeiling)); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::limiter
