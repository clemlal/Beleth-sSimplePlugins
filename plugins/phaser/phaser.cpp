// SPDX-License-Identifier: MIT
// Phaser: a chain of all-pass filters whose notches sweep up and down.
// The filters and the feedback around them are solved without delay, after V. Zavalishin, "The Art of VA Filter
// Design", chapters 3 and 10.
#include <clap/plugin-features.h>

#include <complex>

#include "bsp/core/tempo.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::phaser {

namespace {

constexpr int kMaxStages = 12;
enum Id : uint32_t { kStages = 1, kFrom, kTo, kSync, kRate, kNote, kOffset, kFeedback, kMix, kOutput };

int stageCount(const ParamStore& params) { return 2 * (params.geti(kStages) + 1); }

// The sweep moves evenly in octaves.
double sweepHz(const ParamStore& params, double phase, int side) {
    const double low = std::log(params.get(kFrom)), high = std::log(params.get(kTo));
    const double shift = side == 1 ? params.get(kOffset) / 360.0 : 0.0;
    return std::exp(low + (high - low) * (0.5 + 0.5 * waveAt(Wave::Triangle, phase + shift - 0.25)));
}

// Louder feedback makes sharper and higher peaks. This keeps the average level about the same.
double feedbackTrim(double feedback) { return std::sqrt(1.0 - feedback * feedback); }

struct Chain {
    double state[kMaxStages] = {};

    double process(double in, double g, int stages, double feedback) {
        const double G = g / (1.0 + g), a = 2.0 * G - 1.0;
        // Output of the whole chain is gain * input + rest, which gives the feedback of the very same sample.
        double gain = 1.0, rest = 0.0;
        for (int s = 0; s < stages; ++s) {
            gain *= a;
            rest = a * rest + 2.0 * (1.0 - G) * state[s];
        }
        double x = (in + feedback * rest) / (1.0 - feedback * gain);
        for (int s = 0; s < stages; ++s) {
            const double v = (x - state[s]) * G, low = v + state[s];
            state[s] = low + v;
            x = 2.0 * low - x;
        }
        return x;
    }
};

class PhaserProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (Smoothed* s : {&feedback_, &mix_, &output_}) s->prepare(sampleRate);
        for (Smoothed& s : sweep_) s.prepare(sampleRate, 5.0);
    }

    void reset() override {
        for (Chain& c : chains_) c = Chain();
        clock_.restart();
        update();
        for (Smoothed* s : {&feedback_, &mix_, &output_}) s->snap();
        for (int side = 0; side < 2; ++side) {
            sweep_[side].setTarget(static_cast<float>(sweepHz(params_, 0.0, side)));
            sweep_[side].snap();
        }
    }

    uint32_t tail() const override { return static_cast<uint32_t>(0.5 * sampleRate_); }

    void process(const AudioBlock& block) override {
        update();
        clock_.begin(params_, kSync, block, sampleRate_);
        const int stages = stageCount(params_);
        const double highest = 0.45 * sampleRate_;
        const double low = std::log(params_.get(kFrom)), range = std::log(params_.get(kTo)) - low;
        const double shift = params_.get(kOffset) / 360.0;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const double phase = clock_.next(), feedback = static_cast<double>(feedback_.next());
            const double trim = feedbackTrim(feedback);
            const float mix = mix_.next(), output = output_.next();
            for (int side = 0; side < 2; ++side) {
                const double turn = phase - 0.25 + (side == 1 ? shift : 0.0);
                // Smoothed, so jumps of the song position do not click.
                sweep_[side].setTarget(
                    static_cast<float>(std::exp(low + range * (0.5 + 0.5 * waveAt(Wave::Triangle, turn)))));
                const double hz = std::min(highest, static_cast<double>(sweep_[side].next()));
                const double g = std::tan(kPi * hz / sampleRate_);
                const float in = block.in[side][i];
                const auto wet =
                    static_cast<float>(chains_[side].process(trim * static_cast<double>(in), g, stages, feedback));
                block.out[side][i] = output * (in + mix * (wet - in));
            }
        }
        telemetry_.setMeter(0, sweep_[0].value());
        telemetry_.setMeter(1, sweep_[1].value());
    }

private:
    void update() {
        feedback_.setTarget(params_.getf(kFeedback) * 0.01f);
        mix_.setTarget(params_.getf(kMix) * 0.01f);
        output_.setTarget(params_.gain(kOutput));
    }

    double sampleRate_ = 48000.0;
    SlowClock clock_;
    Chain chains_[2];
    Smoothed feedback_, mix_, output_, sweep_[2];
};

// The frequency response at this moment.
class PhaserGraph final : public Graph {
public:
    float height() const override { return 140.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const DbScale scale{15.0f, -33.0f};
        FrequencyScale::grid(canvas, area);
        scale.grid(canvas, area, 12.0f);
        const ParamStore& params = context.params;
        const double feedback = params.get(kFeedback) * 0.01, mix = params.get(kMix) * 0.01;
        for (int side = 1; side >= 0; --side) {
            double hz = static_cast<double>(context.telemetry.meter(static_cast<size_t>(side)));
            if (hz <= 0.0) hz = sweepHz(params, 0.0, side);
            std::vector<Point> curve;
            for (float x = area.x; x <= area.right(); x += 1.5f) {
                const std::complex<double> s(0.0, FrequencyScale::hz(area, x) / hz);
                const std::complex<double> chain = std::pow((1.0 - s) / (1.0 + s), stageCount(params));
                const std::complex<double> wet = feedbackTrim(feedback) * chain / (1.0 - feedback * chain);
                const auto level = static_cast<float>(std::abs((1.0 - mix) + mix * wet)) * params.gain(kOutput);
                curve.push_back({x, scale.y(area, gainToDb(level))});
            }
            canvas.polyline(curve, side == 0 ? theme::accent : theme::level, side == 0 ? 1.6f : 1.2f);
        }
        canvas.text(area.x + 8.0f, area.y + 10.0f, "Left", 10.0f, theme::accent);
        canvas.text(area.x + 34.0f, area.y + 10.0f, "Right", 10.0f, theme::muted);
    }
    bool tick(GraphContext& context) override {
        const float now = context.telemetry.meter(0) + context.telemetry.meter(1);
        return std::exchange(shown_, now) != now;
    }

private:
    float shown_ = -1.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.phaser";
        p.name = "Beleth Phaser";
        p.description = "Phaser with two to twelve stages";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_PHASER};
        p.params = {
            choice(kStages, "stages", "Stages", {"2", "4", "6", "8", "10", "12"}, 1),
            hertz(kFrom, "from", "Sweep from", 50.0, 5000.0, 250.0),
            hertz(kTo, "to", "Sweep to", 200.0, 15000.0, 2500.0),
        };
        for (const ParamInfo& param : SlowClock::params(kSync, 0.02, 10.0, 0.3, 13)) p.params.push_back(param);
        p.params.push_back(linear(kOffset, "offset", "Left / right", 0.0, 180.0, 0.0, Unit::Degrees));
        p.params.push_back(percent(kFeedback, "feedback", "Feedback", -90.0, 90.0, 0.0));
        p.params.push_back(percent(kMix, "mix", "Mix", 0.0, 100.0, 50.0));
        p.params.push_back(decibels(kOutput, "output", "Output", -12.0, 12.0, 0.0));
        // Two stages make one notch. An even mix makes the notches deepest.
        p.presets = {
            {"Slow four-stage",
             "Two notches and no feedback, the classic guitar pedal",
             {{"stages", "4"}, {"rate", 0.25}, {"from", 200}, {"to", 2000}}},
            {"Electric piano",
             "Six stages in opposite directions left and right, wide and gentle",
             {{"stages", "6"}, {"rate", 0.6}, {"from", 300}, {"to", 3000}, {"offset", 180}, {"mix", 40}}},
            {"Deep sweep",
             "Eight stages with feedback, over five octaves",
             {{"stages", "8"}, {"rate", 0.1}, {"from", 150}, {"to", 5000}, {"feedback", 55}, {"offset", 30}}},
            {"One bar",
             "One sweep per bar, in step with the song",
             {{"stages", "4"}, {"sync", "Notes"}, {"note", "1 bar"}, {"from", 250}, {"to", 4000}, {"feedback", 35}}},
            {"Rotary wobble",
             "Fast and shallow, close to a spinning speaker",
             {{"stages", "4"}, {"rate", 6}, {"from", 500}, {"to", 1200}, {"offset", 90}}},
            {"Pitch wobble",
             "Only the filtered sound: no notches, the phase alone bends the pitch",
             {{"stages", "4"}, {"rate", 5}, {"from", 300}, {"to", 1800}, {"mix", 100}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<PhaserProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<PhaserGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::phaser
