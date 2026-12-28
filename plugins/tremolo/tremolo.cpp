// SPDX-License-Identifier: MIT
// Tremolo, auto-pan and rhythmic gate: the volume of each side follows a slow wave.
#include <clap/plugin-features.h>

#include "bsp/core/tempo.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::tremolo {

namespace {

enum Id : uint32_t { kSync = 1, kRate, kNote, kWave, kDepth, kOffset, kOutput };

float gainAt(Wave wave, double phase, float depth) {
    return 1.0f - depth * static_cast<float>(0.5 - 0.5 * waveAt(wave, phase));
}

class TremoloProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (Smoothed* s : {&depth_, &output_}) s->prepare(sampleRate);
        // Rounds the edges of square waves and ramps, which would click.
        for (Smoothed& s : gain_) s.prepare(sampleRate, 1.0);
    }

    void reset() override {
        clock_.restart();
        update();
        for (Smoothed* s : {&depth_, &output_}) s->snap();
        for (int side = 0; side < 2; ++side) {
            gain_[side].setTarget(gainAt(wave(), side == 1 ? params_.get(kOffset) / 360.0 : 0.0, depth_.value()));
            gain_[side].snap();
        }
    }

    void process(const AudioBlock& block) override {
        update();
        clock_.begin(params_, kSync, block, sampleRate_);
        const Wave shape = wave();
        const double offset = params_.get(kOffset) / 360.0;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const double phase = clock_.next();
            const float depth = depth_.next(), output = output_.next();
            gain_[0].setTarget(gainAt(shape, phase, depth));
            gain_[1].setTarget(gainAt(shape, phase + offset, depth));
            block.out[0][i] = output * gain_[0].next() * block.in[0][i];
            block.out[1][i] = output * gain_[1].next() * block.in[1][i];
        }
        telemetry_.setMeter(0, static_cast<float>(clock_.phase()));
    }

private:
    Wave wave() const { return static_cast<Wave>(params_.geti(kWave)); }
    void update() {
        depth_.setTarget(params_.getf(kDepth) * 0.01f);
        output_.setTarget(params_.gain(kOutput));
    }

    double sampleRate_ = 48000.0;
    SlowClock clock_;
    Smoothed depth_, output_, gain_[2];
};

// The volume of both sides over one turn.
class TremoloGraph final : public Graph {
public:
    float height() const override { return 100.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const Rect plot = area.inset(0.0f, 10.0f);
        for (int quarter = 0; quarter < 4; ++quarter)
            canvas.fillRect({area.x + area.w * static_cast<float>(quarter) / 4.0f - 0.5f, area.y, 1.0f, area.h},
                            theme::grid);
        const auto wave = static_cast<Wave>(context.params.geti(kWave));
        const float depth = context.params.getf(kDepth) * 0.01f;
        for (int side = 1; side >= 0; --side) {
            const double offset = side == 1 ? context.params.get(kOffset) / 360.0 : 0.0;
            std::vector<Point> curve;
            for (float x = 0.0f; x <= area.w; x += 1.0f) {
                const float gain = gainAt(wave, static_cast<double>(x / area.w) + offset, depth);
                curve.push_back({area.x + x, plot.bottom() - gain * plot.h});
            }
            if (side == 0) canvas.fillToBase(curve, area.bottom(), theme::accent.withAlpha(0.1f));
            canvas.polyline(curve, side == 0 ? theme::accent : theme::level, 1.5f);
        }
        canvas.fillRect({area.x + area.w * context.telemetry.meter(0) - 0.5f, area.y, 1.0f, area.h}, theme::text);
        canvas.text(area.x + 8.0f, area.bottom() - 10.0f, "Left", 10.0f, theme::accent);
        canvas.text(area.x + 34.0f, area.bottom() - 10.0f, "Right", 10.0f, theme::muted);
    }
    bool tick(GraphContext& context) override {
        const float now = context.telemetry.meter(0);
        return std::exchange(shown_, now) != now;
    }

private:
    float shown_ = -1.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.tremolo";
        p.name = "Beleth Tremolo";
        p.description = "Tremolo, auto-pan and rhythmic gate";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_TREMOLO};
        p.params = SlowClock::params(kSync, 0.05, 20.0, 5.0, 5);
        p.params.push_back(choice(kWave, "wave", "Shape", waveNames(), 0));
        p.params.push_back(percent(kDepth, "depth", "Depth", 0.0, 100.0, 50.0));
        p.params.push_back(linear(kOffset, "offset", "Left / right", 0.0, 180.0, 0.0, Unit::Degrees));
        p.params.push_back(decibels(kOutput, "output", "Output", -12.0, 12.0, 0.0));
        p.presets = {
            {"Guitar amp",
             "Both sides together at 5.5 Hz, like the tremolo of tube amplifiers",
             {{"rate", 5.5}, {"depth", 55}, {"output", 2}}},
            {"Electric piano",
             "The sound swings between left and right, like a stage piano",
             {{"rate", 4.5}, {"wave", "Triangle"}, {"depth", 60}, {"offset", 180}, {"output", 2}}},
            {"Slow auto-pan",
             "Drifts from side to side in eight seconds",
             {{"rate", 0.12}, {"depth", 70}, {"offset", 180}, {"output", 2}}},
            {"Eighth note pulse",
             "One soft pulse per eighth note, in step with the song",
             {{"sync", "Notes"}, {"note", "1/8"}, {"depth", 70}, {"output", 2.5}}},
            {"Sixteenth note gate",
             "Cuts held chords and pads into a rhythm",
             {{"sync", "Notes"}, {"note", "1/8"}, {"wave", "Square"}, {"depth", 100}, {"output", 2}}},
            {"Pump",
             "Ducks on every beat, as if a kick drum pushed it down",
             {{"sync", "Notes"}, {"note", "1/4"}, {"wave", "Ramp up"}, {"depth", 80}, {"output", 2}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<TremoloProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<TremoloGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::tremolo
