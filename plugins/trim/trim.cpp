// SPDX-License-Identifier: MIT
// Gain, balance, width and polarity. The smallest complete plugin here: start from this one to write your own.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::trim {

namespace {

enum Id : uint32_t { kGain = 1, kBalance, kWidth, kInvertLeft, kInvertRight, kSwap };

class TrimProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        for (Smoothed& s : matrix_) s.prepare(sampleRate);
        for (PeakMeter& m : meters_) m.prepare(sampleRate);
    }

    void reset() override {
        updateMatrix();
        for (Smoothed& s : matrix_) s.snap();
        for (PeakMeter& m : meters_) m.reset();
    }

    void process(const AudioBlock& block) override {
        updateMatrix();
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float left = block.in[0][i], right = block.in[1][i];
            const float ll = matrix_[0].next(), rl = matrix_[1].next(), lr = matrix_[2].next(), rr = matrix_[3].next();
            block.out[0][i] = ll * left + rl * right;
            block.out[1][i] = lr * left + rr * right;
        }
        telemetry_.setMeter(0, meters_[0].process(block.out[0], block.frames));
        telemetry_.setMeter(1, meters_[1].process(block.out[1], block.frames));
    }

private:
    // Every control is linear, so all of them together are one 2x2 matrix.
    void updateMatrix() {
        const float gain = params_.gain(kGain);
        const float balance = params_.getf(kBalance) / 100.0f;
        const float left = gain * std::min(1.0f, 1.0f - balance), right = gain * std::min(1.0f, 1.0f + balance);
        // Divided, not multiplied by 0.01f, which is inexact: 100 % must give exactly 1 to leave the sound untouched.
        const float width = params_.getf(kWidth) / 100.0f;
        const float same = 0.5f * (1.0f + width), other = 0.5f * (1.0f - width);
        const float signLeft = params_.on(kInvertLeft) ? -1.0f : 1.0f,
                    signRight = params_.on(kInvertRight) ? -1.0f : 1.0f;
        const bool swap = params_.on(kSwap);
        const float fromLeft[2] = {swap ? other : same, swap ? same : other};
        const float fromRight[2] = {swap ? same : other, swap ? other : same};
        matrix_[0].setTarget(left * signLeft * fromLeft[0]);
        matrix_[1].setTarget(left * signRight * fromRight[0]);
        matrix_[2].setTarget(right * signLeft * fromLeft[1]);
        matrix_[3].setTarget(right * signRight * fromRight[1]);
    }

    Smoothed matrix_[4];
    PeakMeter meters_[2];
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.trim";
        p.name = "Beleth Trim";
        p.description = "Gain, balance, stereo width and polarity";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY};
        p.params = {
            level(kGain, "gain", "Gain", -60.0, 24.0, 0.0),
            linear(kBalance, "balance", "Balance", -100.0, 100.0, 0.0, Unit::None),
            percent(kWidth, "width", "Width", 0.0, 200.0, 100.0),
            toggle(kInvertLeft, "invert_left", "Invert left", false),
            toggle(kInvertRight, "invert_right", "Invert right", false),
            toggle(kSwap, "swap", "Swap sides", false),
        };
        p.presets = {
            {"Mono check", "Hear what a phone or a club system will play", {{"width", 0}}},
            {"Flip one side", "For a stereo pair with one cable wired backwards", {{"invert_right", true}}},
            {"Swap sides", "Drums from the audience's view instead of the drummer's", {{"swap", true}}},
            {"Narrower", "Leaves the edges of the mix free for other tracks", {{"width", 60}}},
            {"Wider", "Gentle on purpose; check the result in mono", {{"width", 135}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<TrimProcessor>(s, t); };
        p.createGraph = [] {
            return std::make_unique<LevelGraph>(std::vector<std::pair<std::string, size_t>>{{"Left", 0}, {"Right", 1}});
        };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::trim
