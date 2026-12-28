// SPDX-License-Identifier: MIT
// Chorus, flanger, doubler and vibrato: copies of the sound, each with a delay that slowly moves.
// Method: J. Dattorro, "Effect Design, Part 2: Delay-Line Modulation and Chorus", J. Audio Eng. Soc. 45(10), 1997.
#include <clap/plugin-features.h>

#include "bsp/core/tempo.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::chorus {

namespace {

constexpr int kMaxVoices = 6;
constexpr double kMaxDelayMs = 40.0, kMaxDepthMs = 15.0;
enum Id : uint32_t { kVoices = 1, kDelay, kDepth, kRate, kWave, kOffset, kFeedback, kLowCut, kHighCut, kDry, kWet };

// Delay of one voice in milliseconds. The voices are spread evenly over one turn of the wave.
double voiceDelay(const ParamStore& params, int voice, int side, double phase) {
    const double shift =
        static_cast<double>(voice) / params.geti(kVoices) + (side == 1 ? params.get(kOffset) / 360.0 : 0.0);
    const Wave wave = params.geti(kWave) == 0 ? Wave::Sine : Wave::Triangle;
    return params.get(kDelay) + params.get(kDepth) * (0.5 + 0.5 * waveAt(wave, phase + shift));
}

class ChorusProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (DelayLine& line : lines_) line.prepare(msToSamples(kMaxDelayMs + kMaxDepthMs, sampleRate) + 2);
        filter_.prepare(sampleRate);
        for (Smoothed* s : {&dry_, &wet_, &feedback_}) s->prepare(sampleRate);
        for (Smoothed* s : {&delay_, &depth_, &offset_}) s->prepare(sampleRate, 50.0);
        for (Smoothed& s : level_) s.prepare(sampleRate, 30.0);
    }

    void reset() override {
        for (DelayLine& line : lines_) line.reset();
        filter_.reset();
        phase_ = 0.0;
        last_[0] = last_[1] = 0.0f;
        update();
        for (Smoothed* s : {&dry_, &wet_, &feedback_, &delay_, &depth_, &offset_}) s->snap();
        for (Smoothed& s : level_) s.snap();
    }

    uint32_t tail() const override { return static_cast<uint32_t>(sampleRate_); }

    void process(const AudioBlock& block) override {
        update();
        const int voices = params_.geti(kVoices);
        const Wave wave = params_.geti(kWave) == 0 ? Wave::Sine : Wave::Triangle;
        const double step = params_.get(kRate) / sampleRate_;
        const auto samplesPerMs = static_cast<float>(sampleRate_ * 0.001);
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float in[2] = {block.in[0][i], block.in[1][i]};
            const float feedback = feedback_.next(), delay = delay_.next(), depth = depth_.next();
            const double offset = static_cast<double>(offset_.next());
            float level[kMaxVoices], together = 0.0f;
            for (int v = 0; v < kMaxVoices; ++v) together += level[v] = level_[v].next();
            // The voices can add up to more than one, so the feedback is shared between them. This has to follow their
            // real levels: while five of six voices fade out, the sixth alone would otherwise feed back too much.
            const float share = feedback / std::max(1.0f, together);
            float wet[2] = {};
            for (int side = 0; side < 2; ++side) {
                lines_[side].push(in[side] + share * last_[side]);
                for (int v = 0; v < kMaxVoices; ++v) {
                    if (level[v] < 1e-5f) continue;
                    // Voices that are fading out keep moving in the place they had.
                    const double shift = static_cast<double>(v) / std::max(voices, v + 1) + (side == 1 ? offset : 0.0);
                    const auto swing = static_cast<float>(0.5 + 0.5 * waveAt(wave, phase_ + shift));
                    wet[side] +=
                        level[v] * lines_[side].readCubic(std::max(1.0f, (delay + depth * swing) * samplesPerMs));
                }
                last_[side] = wet[side];
            }
            phase_ += step;
            if (phase_ >= 1.0) phase_ -= 1.0;
            filter_.process(wet[0], wet[1]);
            const float dry = dry_.next(), gain = wet_.next();
            block.out[0][i] = dry * in[0] + gain * wet[0];
            block.out[1][i] = dry * in[1] + gain * wet[1];
        }
        telemetry_.setMeter(0, static_cast<float>(phase_));
    }

private:
    void update() {
        const int voices = params_.geti(kVoices);
        for (int v = 0; v < kMaxVoices; ++v)
            level_[v].setTarget(v < voices ? 1.0f / std::sqrt(static_cast<float>(voices)) : 0.0f);
        feedback_.setTarget(params_.getf(kFeedback) * 0.01f);
        delay_.setTarget(params_.getf(kDelay));
        depth_.setTarget(params_.getf(kDepth));
        offset_.setTarget(params_.getf(kOffset) / 360.0f);
        dry_.setTarget(params_.gain(kDry));
        wet_.setTarget(params_.gain(kWet));
        filter_.set(params_.get(kLowCut), params_.get(kHighCut));
    }

    double sampleRate_ = 48000.0, phase_ = 0.0;
    float last_[2] = {};
    DelayLine lines_[2];
    BandLimiter filter_;
    Smoothed dry_, wet_, feedback_, delay_, depth_, offset_, level_[kMaxVoices];
};

// The delay of every voice over one turn of the wave.
class ChorusGraph final : public Graph {
public:
    float height() const override { return 110.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const double longest = context.params.get(kDelay) + context.params.get(kDepth);
        const double top = longest <= 4.5 ? 5.0 : longest <= 9.0 ? 10.0 : longest <= 27.0 ? 30.0 : 60.0;
        const Rect plot = area.inset(0.0f, 8.0f);
        for (int i = 1; i <= 5; ++i) {
            const float y = plot.bottom() - plot.h * static_cast<float>(i) / 5.0f;
            canvas.fillRect({area.x, y - 0.5f, area.w, 1.0f}, theme::grid);
            canvas.text(area.right() - 5.0f, y + 6.0f, std::to_string(static_cast<int>(top) * i / 5) + " ms", 9.0f,
                        theme::muted, Align::Right);
        }
        for (int side = 1; side >= 0; --side)
            for (int v = 0; v < context.params.geti(kVoices); ++v) {
                std::vector<Point> curve;
                for (float x = 0.0f; x <= area.w; x += 3.0f) {
                    const double ms = voiceDelay(context.params, v, side, static_cast<double>(x / area.w));
                    curve.push_back({area.x + x, plot.bottom() - plot.h * static_cast<float>(ms / top)});
                }
                canvas.polyline(curve, side == 0 ? theme::accent : theme::level, 1.3f);
            }
        const float now = area.x + area.w * context.telemetry.meter(0);
        canvas.fillRect({now - 0.5f, area.y, 1.0f, area.h}, theme::text);
        canvas.text(area.x + 8.0f, area.y + 10.0f, "Left", 10.0f, theme::accent);
        canvas.text(area.x + 34.0f, area.y + 10.0f, "Right", 10.0f, theme::muted);
    }
    bool tick(GraphContext& context) override { return std::exchange(shown_, context.telemetry.meter(0)) != shown_; }

private:
    float shown_ = -1.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.chorus";
        p.name = "Beleth Chorus";
        p.description = "Chorus, flanger, doubler and vibrato";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_CHORUS, CLAP_PLUGIN_FEATURE_FLANGER};
        p.params = {
            integer(kVoices, "voices", "Voices", 1, kMaxVoices, 2),
            milliseconds(kDelay, "delay", "Delay", 0.1, kMaxDelayMs, 6.0),
            milliseconds(kDepth, "depth", "Depth", 0.0, kMaxDepthMs, 3.0),
            hertz(kRate, "rate", "Rate", 0.02, 12.0, 0.5),
            choice(kWave, "wave", "Movement", {"Sine", "Triangle"}, 0),
            linear(kOffset, "offset", "Left / right", 0.0, 180.0, 90.0, Unit::Degrees),
            percent(kFeedback, "feedback", "Feedback", -95.0, 95.0, 0.0),
            hertz(kLowCut, "low_cut", "Low cut", 20.0, 2000.0, 20.0),
            hertz(kHighCut, "high_cut", "High cut", 1000.0, 20000.0, 20000.0),
            level(kDry, "dry", "Dry", -60.0, 6.0, -3.0),
            level(kWet, "wet", "Wet", -60.0, 6.0, -3.0),
        };
        // The pitch moves by pi x depth x rate: 1.3 ms at 5.5 Hz is about 40 cents.
        p.presets = {
            {"Synth chorus",
             "Opposite movement left and right, like 1980s polysynths",
             {{"voices", 1},
              {"delay", 1.6},
              {"depth", 3.6},
              {"rate", 0.5},
              {"wave", "Triangle"},
              {"offset", 180},
              {"high_cut", 10000}}},
            {"Ensemble",
             "Three voices and no dry sound, like string machines",
             {{"voices", 3}, {"delay", 5}, {"depth", 4}, {"rate", 0.65}, {"offset", 60}, {"dry", -60}, {"wet", 0}}},
            {"Bass chorus",
             "Moves only what is above 250 Hz, so the low end stays solid",
             {{"voices", 2}, {"delay", 8}, {"depth", 2.5}, {"rate", 0.4}, {"low_cut", 250}, {"dry", 0}, {"wet", -5}}},
            {"Doubler",
             "Two takes a few hundredths of a second late, for vocals and guitars",
             {{"voices", 2},
              {"delay", 18},
              {"depth", 5},
              {"rate", 0.25},
              {"offset", 180},
              {"low_cut", 150},
              {"dry", 0},
              {"wet", -8}}},
            {"Flanger",
             "Under 5 ms with feedback: the comb filter you can hear sweeping",
             {{"voices", 1},
              {"delay", 0.3},
              {"depth", 4},
              {"rate", 0.15},
              {"wave", "Triangle"},
              {"offset", 30},
              {"feedback", 60}}},
            {"Hollow flanger",
             "Negative feedback keeps the odd harmonics, for a pipe-like sound",
             {{"voices", 1},
              {"delay", 0.3},
              {"depth", 3},
              {"rate", 0.12},
              {"wave", "Triangle"},
              {"offset", 30},
              {"feedback", -70}}},
            {"Vibrato",
             "Only the moving copy: 40 cents up and down, as wide as a singer's",
             {{"voices", 1}, {"delay", 1}, {"depth", 1.3}, {"rate", 5.5}, {"offset", 0}, {"dry", -60}, {"wet", 0}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ChorusProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<ChorusGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::chorus
