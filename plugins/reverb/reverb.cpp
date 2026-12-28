// SPDX-License-Identifier: MIT
// Algorithmic reverb: diffusion into an eight-line feedback delay network.
// Background: J.-M. Jot and A. Chaigne, "Digital Delay Networks for Designing Artificial Reverberators", AES 90, 1991.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::reverb {

namespace {

enum Id : uint32_t { kPreDelay = 1, kSize, kDecay, kDamping, kWidth, kLowCut, kHighCut, kDry, kWet };

constexpr int kLines = 8;
constexpr double kMaxPreDelayMs = 250.0;
constexpr double kMaxScale = 1.6;
// Line lengths in ms at 100% size, spread roughly evenly on a log scale with no simple ratios between them.
constexpr double kLengthsMs[kLines] = {29.93, 34.71, 40.17, 46.61, 53.93, 62.51, 72.37, 83.89};
constexpr double kDiffuserMs[2][4] = {{4.77, 3.59, 12.73, 9.31}, {5.03, 3.41, 13.27, 8.87}};

double sizeScale(double percent) { return 0.15 + percent * 0.01 * (kMaxScale - 0.15); }

class AllPass {
public:
    void prepare(double ms, double sampleRate) {
        delay_ = std::max(1u, msToSamples(ms, sampleRate));
        line_.prepare(delay_);
    }
    void reset() { line_.reset(); }
    float process(float x) {
        constexpr float kAmount = 0.62f;
        const float delayed = line_.read(delay_ - 1);
        const float fed = x + kAmount * delayed;
        line_.push(fed);
        return delayed - kAmount * fed;
    }

private:
    DelayLine line_;
    uint32_t delay_ = 1;
};

class ReverbProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (int c = 0; c < 2; ++c) {
            preDelay_[c].prepare(msToSamples(kMaxPreDelayMs, sampleRate) + 1);
            for (int i = 0; i < 4; ++i) diffusers_[c][i].prepare(kDiffuserMs[c][i], sampleRate);
        }
        for (int i = 0; i < kLines; ++i) {
            lines_[i].prepare(msToSamples(kLengthsMs[i] * kMaxScale + 2.0, sampleRate));
            const double rate = 0.31 + 0.083 * i;  // Hz, slow and all different.
            stepCos_[i] = static_cast<float>(std::cos(2.0 * kPi * rate / sampleRate));
            stepSin_[i] = static_cast<float>(std::sin(2.0 * kPi * rate / sampleRate));
        }
        depth_ = static_cast<float>(0.00012 * sampleRate);
        filter_.prepare(sampleRate);
        for (Smoothed* s : {&dry_, &wet_, &width_}) s->prepare(sampleRate);
        preDelaySamples_.prepare(sampleRate, 60.0);
        scale_.prepare(sampleRate, 120.0);
    }

    void reset() override {
        for (int c = 0; c < 2; ++c) {
            preDelay_[c].reset();
            for (AllPass& a : diffusers_[c]) a.reset();
        }
        for (int i = 0; i < kLines; ++i) {
            lines_[i].reset();
            damped_[i] = 0.0f;
            const double phase = 2.0 * kPi * i / kLines;
            oscillatorCos_[i] = static_cast<float>(std::cos(phase));
            oscillatorSin_[i] = static_cast<float>(std::sin(phase));
        }
        filter_.reset();
        update();
        for (Smoothed* s : {&dry_, &wet_, &width_, &preDelaySamples_, &scale_}) s->snap();
    }

    uint32_t tail() const override {
        return static_cast<uint32_t>((4.0 / 3.0 * params_.get(kDecay) + 0.001 * params_.get(kPreDelay)) * sampleRate_);
    }

    void process(const AudioBlock& block) override {
        update();
        for (uint32_t n = 0; n < block.frames; ++n) {
            const float dryLeft = block.in[0][n], dryRight = block.in[1][n];
            preDelay_[0].push(dryLeft);
            preDelay_[1].push(dryRight);
            const float wait = preDelaySamples_.next();
            float left = preDelay_[0].readInterpolated(wait), right = preDelay_[1].readInterpolated(wait);
            filter_.process(left, right);
            for (AllPass& a : diffusers_[0]) left = a.process(left);
            for (AllPass& a : diffusers_[1]) right = a.process(right);

            const float scale = scale_.next();
            float outputs[kLines];
            for (int i = 0; i < kLines; ++i) {
                // A slow rotation moves each line by a few samples, which hides metallic resonances.
                const float c = oscillatorCos_[i] * stepCos_[i] - oscillatorSin_[i] * stepSin_[i];
                oscillatorSin_[i] = oscillatorCos_[i] * stepSin_[i] + oscillatorSin_[i] * stepCos_[i];
                oscillatorCos_[i] = c;
                const float out = lines_[i].readInterpolated(lengths_[i] * scale + depth_ * (1.0f + c));
                damped_[i] += damping_ * (out - damped_[i]);
                outputs[i] = damped_[i] * gains_[i];
            }
            // Householder reflection: mixes every line into every other one without changing the energy.
            float sum = 0.0f;
            for (const float o : outputs) sum += o;
            sum *= 2.0f / kLines;
            for (int i = 0; i < kLines; ++i) lines_[i].push(((i & 1) == 0 ? left : right) + outputs[i] - sum);

            const float wetLeft = 0.5f * (outputs[0] - outputs[2] + outputs[4] - outputs[6]);
            const float wetRight = 0.5f * (outputs[1] - outputs[3] + outputs[5] - outputs[7]);
            const float mid = 0.5f * (wetLeft + wetRight), side = 0.5f * (wetLeft - wetRight) * width_.next();
            const float dry = dry_.next(), wet = wet_.next();
            block.out[0][n] = dry * dryLeft + wet * (mid + side);
            block.out[1][n] = dry * dryRight + wet * (mid - side);
        }
        // The rotations drift by rounding; pull them back to unit length.
        for (int i = 0; i < kLines; ++i) {
            const float fix =
                1.5f - 0.5f * (oscillatorCos_[i] * oscillatorCos_[i] + oscillatorSin_[i] * oscillatorSin_[i]);
            oscillatorCos_[i] *= fix;
            oscillatorSin_[i] *= fix;
        }
    }

private:
    void update() {
        const double scale = sizeScale(params_.get(kSize)), decay = params_.get(kDecay);
        scale_.setTarget(static_cast<float>(scale));
        preDelaySamples_.setTarget(static_cast<float>(params_.get(kPreDelay) * 0.001 * sampleRate_));
        for (int i = 0; i < kLines; ++i) {
            lengths_[i] = static_cast<float>(kLengthsMs[i] * 0.001 * sampleRate_);
            // Loss per pass that adds up to 60 dB over the decay time.
            gains_[i] = static_cast<float>(std::pow(10.0, -3.0 * kLengthsMs[i] * 0.001 * scale / decay));
        }
        const double cutoff = 18000.0 * std::pow(0.06, params_.get(kDamping) * 0.01);
        damping_ = static_cast<float>(1.0 - std::exp(-2.0 * kPi * std::min(cutoff, sampleRate_ * 0.45) / sampleRate_));
        filter_.set(params_.get(kLowCut), params_.get(kHighCut));
        dry_.setTarget(params_.gain(kDry));
        wet_.setTarget(params_.gain(kWet));
        width_.setTarget(params_.getf(kWidth) * 0.01f);
    }

    double sampleRate_ = 48000.0;
    DelayLine preDelay_[2], lines_[kLines];
    AllPass diffusers_[2][4];
    BandLimiter filter_;
    float lengths_[kLines] = {}, gains_[kLines] = {}, damped_[kLines] = {};
    float oscillatorCos_[kLines] = {}, oscillatorSin_[kLines] = {}, stepCos_[kLines] = {}, stepSin_[kLines] = {};
    float damping_ = 1.0f, depth_ = 0.0f;
    Smoothed dry_, wet_, width_, preDelaySamples_, scale_;
};

// How the reverb fades over time.
class ReverbGraph final : public Graph {
public:
    float height() const override { return 90.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const double decay = context.params.get(kDecay), preDelay = context.params.get(kPreDelay) * 0.001;
        const double span = std::max(1.0, std::ceil((decay + preDelay) * 1.1));
        const double step = span > 10.0 ? 5.0 : span > 4.0 ? 1.0 : 0.5;
        for (double s = step; s < span; s += step) {
            const float x = area.x + area.w * static_cast<float>(s / span);
            canvas.fillRect({x - 0.5f, area.y, 1.0f, area.h}, theme::grid);
            canvas.text(x + 3.0f, area.bottom() - 7.0f, std::to_string(s).substr(0, 3) + " s", 9.0f, theme::muted);
        }
        const DbScale scale{6.0f, -60.0f};
        const auto x = [&](double s) { return area.x + area.w * static_cast<float>(s / span); };
        const std::vector<Point> tail = {{x(preDelay), scale.y(area, 0.0f)},
                                         {x(preDelay + decay), scale.y(area, -60.0f)}};
        canvas.fillToBase(tail, area.bottom(), theme::level.withAlpha(0.3f));
        canvas.polyline(tail, theme::accent, 1.6f);
        canvas.fillRect({area.x, scale.y(area, 0.0f), 3.0f, area.bottom() - scale.y(area, 0.0f)}, theme::text, 1.0f);
    }
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.reverb";
        p.name = "Beleth Reverb";
        p.description = "Light algorithmic reverb, from small rooms to long halls";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_REVERB};
        p.params = {
            milliseconds(kPreDelay, "predelay", "Pre-delay", 0.0, kMaxPreDelayMs, 10.0),
            percent(kSize, "size", "Size", 0.0, 100.0, 55.0),
            logarithmic(kDecay, "decay", "Decay", 0.1, 20.0, 1.8, Unit::Seconds),
            percent(kDamping, "damping", "Damping", 0.0, 100.0, 40.0),
            percent(kWidth, "width", "Width", 0.0, 100.0, 100.0),
            hertz(kLowCut, "low_cut", "Low cut", 20.0, 2000.0, 80.0),
            hertz(kHighCut, "high_cut", "High cut", 500.0, 20000.0, 20000.0),
            level(kDry, "dry", "Dry", -60.0, 6.0, 0.0),
            level(kWet, "wet", "Wet", -60.0, 6.0, -12.0),
        };
        // Decay times follow measured rooms. The pre-delay keeps consonants and attacks clear of the tail, and the low
        // cut stops bass from building up.
        p.presets = {
            {"Small room",
             "Glues dry recordings together without an audible tail",
             {{"predelay", 0},
              {"size", 20},
              {"decay", 0.4},
              {"damping", 50},
              {"low_cut", 150},
              {"high_cut", 9000},
              {"wet", -12}}},
            {"Drum room",
             "Short enough to be gone before the next beat",
             {{"predelay", 8},
              {"size", 35},
              {"decay", 0.8},
              {"damping", 35},
              {"low_cut", 120},
              {"high_cut", 12000},
              {"wet", -11}}},
            {"Voice plate",
             "Bright and dense; the 25 ms gap keeps the words clear",
             {{"predelay", 25},
              {"size", 45},
              {"decay", 1.6},
              {"damping", 15},
              {"low_cut", 250},
              {"high_cut", 11000},
              {"wet", -14}}},
            {"Concert hall",
             "Two seconds, what good symphony halls measure",
             {{"predelay", 25},
              {"size", 80},
              {"decay", 2},
              {"damping", 45},
              {"low_cut", 100},
              {"high_cut", 9000},
              {"wet", -11}}},
            {"Cathedral",
             "Six seconds of stone, for slow and sparse music",
             {{"predelay", 45},
              {"size", 100},
              {"decay", 6},
              {"damping", 55},
              {"low_cut", 120},
              {"high_cut", 7000},
              {"wet", -12}}},
            {"Endless pad",
             "Turns single notes into a background",
             {{"predelay", 0}, {"size", 100}, {"decay", 15}, {"damping", 30}, {"low_cut", 200}, {"wet", -6}}},
            {"Hall on a send",
             "No dry sound, for an effects bus",
             {{"predelay", 25},
              {"size", 80},
              {"decay", 2},
              {"damping", 45},
              {"low_cut", 200},
              {"high_cut", 9000},
              {"dry", -60},
              {"wet", 0}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ReverbProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<ReverbGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::reverb
