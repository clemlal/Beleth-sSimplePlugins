// SPDX-License-Identifier: MIT
// Test signals: steady tones, noise and a sweep, at exact levels.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/oscillator.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::tone {

namespace {

enum Id : uint32_t { kOn = 1, kSignal, kFrequency, kSweep, kLevel, kSides, kThrough };
enum class Signal { Sine, Triangle, Saw, Square, White, Pink, Sweep };
enum class Sides { Both, Left, Right, Opposite };
constexpr double kSweepFrom = 20.0, kSweepTo = 20000.0;

class ToneProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (Smoothed* s : {&left_, &right_, &through_}) s->prepare(sampleRate);
        for (PeakMeter& m : meters_) m.prepare(sampleRate);
        pink_.prepare(sampleRate);
    }

    uint32_t tail() const override { return params_.on(kOn) ? kEndless : 0; }

    void reset() override {
        phase_ = position_ = 0.0;
        wasSweeping_ = false;
        pink_.reset();
        noise_ = NoiseSource();
        update();
        for (Smoothed* s : {&left_, &right_, &through_}) s->snap();
        for (PeakMeter& m : meters_) m.reset();
    }

    void process(const AudioBlock& block) override {
        update();
        const auto signal = static_cast<Signal>(params_.geti(kSignal));
        // A sweep starts from the bottom when it is switched on.
        const bool sweeping = params_.on(kOn) && signal == Signal::Sweep;
        if (sweeping && !wasSweeping_) phase_ = position_ = 0.0;
        wasSweeping_ = sweeping;
        const double sweepStep = 1.0 / (params_.get(kSweep) * sampleRate_);
        const double top = std::min(kSweepTo, 0.45 * sampleRate_);
        double step = std::min(0.45, params_.get(kFrequency) / sampleRate_);

        for (uint32_t i = 0; i < block.frames; ++i) {
            double value = 0.0;
            switch (signal) {
                case Signal::Triangle: value = triangleWave(phase_, step); break;
                case Signal::Saw: value = sawWave(phase_, step); break;
                case Signal::Square: value = squareWave(phase_, step); break;
                case Signal::White: value = kUniformToRms * noise_.next(); break;
                case Signal::Pink: value = pink_.process(kUniformToRms * noise_.next()); break;
                case Signal::Sweep:
                    // Equal time per octave.
                    step = kSweepFrom * std::pow(top / kSweepFrom, position_) / sampleRate_;
                    position_ += sweepStep;
                    if (position_ >= 1.0) position_ -= 1.0;
                    [[fallthrough]];
                case Signal::Sine: value = std::sin(2.0 * kPi * phase_); break;
            }
            phase_ += step;
            if (phase_ >= 1.0) phase_ -= 1.0;
            const auto sample = static_cast<float>(value);
            const float through = through_.next();
            block.out[0][i] = through * block.in[0][i] + left_.next() * sample;
            block.out[1][i] = through * block.in[1][i] + right_.next() * sample;
        }
        telemetry_.setMeter(0, meters_[0].process(block.out[0], block.frames));
        telemetry_.setMeter(1, meters_[1].process(block.out[1], block.frames));
    }

private:
    void update() {
        const auto sides = static_cast<Sides>(params_.geti(kSides));
        const float gain = params_.on(kOn) ? params_.gain(kLevel) : 0.0f;
        left_.setTarget(sides == Sides::Right ? 0.0f : gain);
        right_.setTarget(sides == Sides::Left ? 0.0f : sides == Sides::Opposite ? -gain : gain);
        through_.setTarget(params_.on(kThrough) ? 1.0f : 0.0f);
    }

    double sampleRate_ = 48000.0, phase_ = 0.0, position_ = 0.0;
    bool wasSweeping_ = false;
    NoiseSource noise_;
    PinkFilter pink_;
    Smoothed left_, right_, through_;
    PeakMeter meters_[2];
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.tone";
        p.name = "Beleth Tone";
        p.description = "Test tones, noise and sweeps at exact levels";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY};
        p.params = {
            toggle(kOn, "on", "On", false),
            choice(kSignal, "signal", "Signal",
                   {"Sine", "Triangle", "Saw", "Square", "White noise", "Pink noise", "Sweep"}, 0),
            hertz(kFrequency, "frequency", "Frequency", 20.0, 20000.0, 1000.0),
            linear(kSweep, "sweep", "Sweep time", 1.0, 60.0, 10.0, Unit::Seconds),
            level(kLevel, "level", "Level", -80.0, 0.0, -20.0),
            choice(kSides, "sides", "Sides", {"Both", "Left", "Right", "Opposite"}, 0),
            toggle(kThrough, "through", "Keep the input", false),
        };
        // Level is the peak of the waves, and the average (RMS) of the noises.
        p.presets = {
            {"Line-up tone, -18 dB", "1 kHz at the European alignment level, EBU R 68", {{"on", true}, {"level", -18}}},
            {"Line-up tone, -20 dB",
             "1 kHz at the American alignment level, SMPTE RP 155",
             {{"on", true}, {"level", -20}}},
            {"Speaker level",
             "Set each speaker in turn to the same sound level",
             {{"on", true}, {"signal", "Pink noise"}, {"level", -20}, {"sides", "Left"}}},
            {"Speaker wiring",
             "If this sounds fuller than both sides, one is wired backwards",
             {{"on", true}, {"signal", "Pink noise"}, {"level", -20}, {"sides", "Opposite"}}},
            {"Sweep",
             "20 Hz to 20 kHz in ten seconds, to find rattles and room resonances",
             {{"on", true}, {"signal", "Sweep"}, {"level", -20}, {"sweep", 10}}},
            {"Tuning note", "The A at 440 Hz", {{"on", true}, {"frequency", 440}, {"level", -20}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ToneProcessor>(s, t); };
        p.createGraph = [] {
            return std::make_unique<LevelGraph>(std::vector<std::pair<std::string, size_t>>{{"Left", 0}, {"Right", 1}});
        };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::tone
