// SPDX-License-Identifier: MIT
// Reshapes how hard notes are played, and loosens machine-like parts.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::velocity {

namespace {

enum Id : uint32_t { kCurve = 1, kSoftest, kHardest, kRandom, kTiming };

// Position between the softest and the hardest note. The curve is a power function through both ends.
double shaped(const ParamStore& params, double velocity) {
    const double x = std::clamp((velocity - 1.0) / 126.0, 0.0, 1.0);
    const double y = std::pow(x, std::exp2(-params.get(kCurve) / 50.0));
    return params.get(kSoftest) + y * (params.get(kHardest) - params.get(kSoftest));
}

class VelocityProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

private:
    struct Held {
        Pressed note;
        int64_t delay = 0;
    };

    void keyDown(int channel, int key, int velocity) override {
        Held& held = held_.at(channel, key);
        release(held.note, held.delay);
        const double spread = params_.get(kRandom) * 0.01 * 63.5;
        const double result = shaped(params_, velocity) + spread * (2.0 * random() - 1.0);
        const int out = std::clamp(static_cast<int>(std::lround(result)), 1, 127);
        // The same delay for both ends of the note, so that its length stays as played.
        held.delay = static_cast<int64_t>(random() * params_.get(kTiming) * 0.001 * sampleRate_);
        held.note = press(channel, key, out, held.delay);
        telemetry_.setMeter(0, static_cast<float>(velocity));
        telemetry_.setMeter(1, static_cast<float>(out));
    }
    void keyUp(int channel, int key) override {
        Held& held = held_.at(channel, key);
        release(held.note, held.delay);
    }
    void forget() override { held_.clear(); }

    PerKey<Held> held_;
};

// Velocity in across, velocity out upwards, with a dot for the last note.
class CurveGraph final : public Graph {
public:
    float height() const override { return 150.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const auto at = [&area](double in, double out) {
            return Point{area.x + area.w * static_cast<float>(in / 127.0),
                         area.bottom() - area.h * static_cast<float>(out / 127.0)};
        };
        for (const double v : {32.0, 64.0, 96.0}) {
            canvas.line(at(v, 0), at(v, 127), theme::grid);
            canvas.line(at(0, v), at(127, v), theme::grid);
        }
        canvas.line(at(0, 0), at(127, 127), theme::track);
        std::vector<Point> curve, high, low;
        const double spread = context.params.get(kRandom) * 0.01 * 63.5;
        for (int v = 1; v <= 127; ++v) {
            const double out = shaped(context.params, v);
            curve.push_back(at(v, out));
            high.push_back(at(v, std::min(127.0, out + spread)));
            low.push_back(at(v, std::max(1.0, out - spread)));
        }
        if (spread > 0.0)
            for (const std::vector<Point>& edge : {high, low})
                canvas.polyline(edge, theme::accent.withAlpha(0.35f), 1.0f);
        canvas.polyline(curve, theme::accent, 1.5f);
        const float in = context.telemetry.meter(0), out = context.telemetry.meter(1);
        if (in > 0.0f) canvas.circle(at(in, out), 3.5f, theme::text);
        canvas.text(area.x + 8, area.y + 11, "Out / in", 10.0f, theme::muted);
    }
    bool tick(GraphContext& context) override {
        const std::pair<float, float> now = {context.telemetry.meter(0), context.telemetry.meter(1)};
        return std::exchange(shown_, now) != now;
    }

private:
    std::pair<float, float> shown_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.velocity";
        p.name = "Beleth Velocity";
        p.description = "MIDI: velocity curve, limits and human feel";
        p.noteEffect = true;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY};
        p.params = {
            linear(kCurve, "curve", "Curve", -100.0, 100.0, 0.0, Unit::None),
            integer(kSoftest, "softest", "Softest", 1, 127, 1),
            integer(kHardest, "hardest", "Hardest", 1, 127, 127),
            percent(kRandom, "random", "Random force", 0.0, 100.0, 0.0),
            milliseconds(kTiming, "timing", "Random timing", 0.0, 50.0, 0.0),
        };
        p.presets = {
            {"Heavy keyboard", "When a stiff keyboard only gives soft notes", {{"curve", 40}}},
            {"Light keyboard", "When every note comes out too loud", {{"curve", -40}}},
            {"Even playing", "Half the range: a compressor for playing", {{"softest", 55}, {"hardest", 105}}},
            {"All the same", "Every note at 100, like an old drum machine", {{"softest", 100}, {"hardest", 100}}},
            {"Human", "Up to 8 ms late: felt as groove, not heard as a mistake", {{"random", 10}, {"timing", 8}}},
            {"Loose hi-hat",
             "Programmed sixteenths, less like a machine gun",
             {{"softest", 40}, {"hardest", 110}, {"random", 22}, {"timing", 5}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<VelocityProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<CurveGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::velocity
