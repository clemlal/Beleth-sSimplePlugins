// SPDX-License-Identifier: MIT
// Saturation, from tape warmth to fuzz. Four times oversampled, and the curves are averaged between samples:
// J. D. Parker, V. Zavalishin and E. Le Bivic, "Reducing the Aliasing of Nonlinear Waveshaping Using Continuous-Time
// Convolution", DAFx 2016.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/oversampler.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::saturator {

namespace {

enum Id : uint32_t { kShape = 1, kDrive, kEven, kLowCut, kHighCut, kMix, kMatch, kOutput };
enum class Shape { Soft, Hard, Fold };

double curve(Shape shape, double x) {
    switch (shape) {
        case Shape::Hard: return std::clamp(x, -1.0, 1.0);
        case Shape::Fold: return std::sin(0.5 * kPi * x);
        case Shape::Soft: break;
    }
    return std::tanh(x);
}

// Area under the curve.
double integral(Shape shape, double x) {
    const double a = std::fabs(x);
    switch (shape) {
        case Shape::Hard: return a < 1.0 ? 0.5 * x * x : a - 0.5;
        case Shape::Fold: return -2.0 / kPi * std::cos(0.5 * kPi * x);
        case Shape::Soft: break;
    }
    return a + std::log1p(std::exp(-2.0 * a)) - 0.69314718055994531;
}

// Moving the curve off centre makes even harmonics.
double biasOf(const ParamStore& params) { return params.get(kEven) * 0.01 * 0.6; }

// How much louder a sine of -12 dBFS comes out, so that this can be taken back.
double loudnessChange(Shape shape, double drive, double bias) {
    constexpr int kSteps = 64;
    constexpr double kReference = 0.25;
    double sum = 0.0, squares = 0.0;
    for (int i = 0; i < kSteps; ++i) {
        const double y = curve(shape, drive * kReference * std::sin(2.0 * kPi * (i + 0.5) / kSteps) + bias);
        sum += y;
        squares += y * y;
    }
    const double mean = sum / kSteps;
    return std::sqrt(std::max(1e-9, squares / kSteps - mean * mean)) / (kReference * std::sqrt(0.5));
}

class SaturatorProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        filter_.prepare(sampleRate);
        blockDc_ = SvfCoefficients::make(FilterType::HighPass, 5.0, kButterworthQ, 0.0, sampleRate);
        for (Smoothed* s : {&drive_, &bias_, &mix_, &trim_, &output_}) s->prepare(sampleRate, 20.0);
    }

    void reset() override {
        for (Oversampler& o : oversamplers_) o.reset();
        for (Side& s : sides_) s = Side();
        for (Svf& f : dc_) f.reset();
        filter_.reset();
        matchedDrive_ = -1.0;
        update();
        for (Smoothed* s : {&drive_, &bias_, &mix_, &trim_, &output_}) s->snap();
    }

    uint32_t latency(double) const override { return Oversampler::kLatency; }
    // The filter that removes DC works at 5 Hz, so it settles slowly.
    uint32_t tail() const override { return static_cast<uint32_t>(0.4 * sampleRate_); }

    void process(const AudioBlock& block) override {
        update();
        const auto shape = static_cast<Shape>(params_.geti(kShape));
        float peak = 0.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const auto drive = static_cast<double>(drive_.next()), bias = static_cast<double>(bias_.next());
            const auto mix = static_cast<double>(mix_.next()), trim = static_cast<double>(trim_.next());
            const float output = output_.next();
            float wet[2], dry[2];
            for (int side = 0; side < 2; ++side) {
                const float in = block.in[side][i];
                peak = std::max(peak, std::fabs(in));
                Side& s = sides_[side];
                // Dry and wet go through the same filters, so mixing them never hollows out the sound.
                float dryPart = 0.0f;
                wet[side] = oversamplers_[2 * side].process(
                    in, [&](double x) { return trim * s.shape(shape, drive * x + bias); });
                dryPart = oversamplers_[2 * side + 1].process(in, [&](double x) { return s.average(x); });
                wet[side] = dc_[side].process(blockDc_, wet[side]);
                dry[side] = dryPart;
            }
            filter_.process(wet[0], wet[1]);
            for (int side = 0; side < 2; ++side)
                block.out[side][i] = output * (dry[side] + static_cast<float>(mix) * (wet[side] - dry[side]));
        }
        level_ = std::max(peak, level_ * std::exp(-static_cast<float>(block.frames / sampleRate_) * 6.0f));
        telemetry_.setMeter(0, level_);
    }

private:
    struct Side {
        double last = 0.0, lastIntegral = 0.0, lastDry = 0.0;
        Shape lastShape = Shape::Soft;
        bool started = false;

        double shape(Shape shape, double x) {
            if (!started || shape != lastShape) lastIntegral = integral(shape, last);
            started = true;
            lastShape = shape;
            const double area = integral(shape, x), distance = x - last;
            const double y =
                std::fabs(distance) > 1e-4 ? (area - lastIntegral) / distance : curve(shape, 0.5 * (x + last));
            last = x;
            lastIntegral = area;
            return y;
        }
        double average(double x) { return 0.5 * (x + std::exchange(lastDry, x)); }
    };

    void update() {
        const double drive = std::pow(10.0, params_.get(kDrive) / 20.0), bias = biasOf(params_);
        const int shape = params_.geti(kShape);
        if (drive != matchedDrive_ || bias != matchedBias_ || shape != matchedShape_) {
            change_ = loudnessChange(static_cast<Shape>(shape), drive, bias);
            matchedDrive_ = drive;
            matchedBias_ = bias;
            matchedShape_ = shape;
        }
        drive_.setTarget(static_cast<float>(drive));
        bias_.setTarget(static_cast<float>(bias));
        mix_.setTarget(params_.getf(kMix) * 0.01f);
        trim_.setTarget(params_.on(kMatch) ? static_cast<float>(1.0 / change_) : 1.0f);
        output_.setTarget(params_.gain(kOutput));
        filter_.set(params_.get(kLowCut), params_.get(kHighCut));
    }

    double sampleRate_ = 48000.0, change_ = 1.0, matchedDrive_ = -1.0, matchedBias_ = 0.0;
    int matchedShape_ = -1;
    float level_ = 0.0f;
    Oversampler oversamplers_[4];
    Side sides_[2];
    SvfCoefficients blockDc_;
    Svf dc_[2];
    BandLimiter filter_;
    Smoothed drive_, bias_, mix_, trim_, output_;
};

// The curve from input to output, with the part the sound is using in blue.
class SaturatorGraph final : public Graph {
public:
    float height() const override { return 150.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const auto shape = static_cast<Shape>(context.params.geti(kShape));
        const double drive = std::pow(10.0, context.params.get(kDrive) / 20.0), bias = biasOf(context.params);
        const float mix = context.params.getf(kMix) * 0.01f;
        const Rect plot = area;
        for (int quarter = 1; quarter < 4; ++quarter) {
            const float at = static_cast<float>(quarter) / 4.0f;
            canvas.fillRect({plot.x + plot.w * at - 0.5f, area.y, 1.0f, area.h}, theme::grid);
            canvas.fillRect({area.x, area.y + area.h * at - 0.5f, area.w, 1.0f}, theme::grid);
        }
        const float used = std::min(1.0f, context.telemetry.meter(0));
        std::vector<Point> all, active;
        for (float x = -1.0f; x <= 1.0f; x += 0.01f) {
            const auto y = static_cast<float>(curve(shape, drive * static_cast<double>(x) + bias) - curve(shape, bias));
            const float shown = std::clamp(x + mix * (y - x), -1.05f, 1.05f);
            const Point p = {plot.centerX() + x * plot.w * 0.5f, plot.centerY() - shown * plot.h * 0.47f};
            all.push_back(p);
            if (std::fabs(x) <= used) active.push_back(p);
        }
        canvas.polyline(all, theme::level, 1.4f);
        if (active.size() > 1) canvas.polyline(active, theme::accent, 2.4f);
        canvas.text(area.x + 8.0f, area.y + 10.0f, "Out", 10.0f, theme::muted);
        canvas.text(area.right() - 8.0f, area.bottom() - 10.0f, "In", 10.0f, theme::muted, Align::Right);
    }
    bool tick(GraphContext& context) override {
        const float now = context.telemetry.meter(0);
        const bool moved = std::fabs(now - shown_) > 0.002f;
        if (moved) shown_ = now;
        return moved;
    }

private:
    float shown_ = 0.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.saturator";
        p.name = "Beleth Saturator";
        p.description = "Saturation, from tape warmth to fuzz";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_DISTORTION};
        p.params = {
            choice(kShape, "shape", "Curve", {"Soft", "Hard", "Fold"}, 0),
            decibels(kDrive, "drive", "Drive", 0.0, 40.0, 6.0),
            percent(kEven, "even", "Even harmonics", 0.0, 100.0, 0.0),
            hertz(kLowCut, "low_cut", "Low cut", 20.0, 2000.0, 20.0),
            hertz(kHighCut, "high_cut", "High cut", 1000.0, 20000.0, 20000.0),
            percent(kMix, "mix", "Mix", 0.0, 100.0, 100.0),
            toggle(kMatch, "match", "Keep the volume", true),
            decibels(kOutput, "output", "Output", -24.0, 12.0, 0.0),
        };
        // Odd harmonics sound fuller and harder, even ones warmer: the second harmonic is simply the octave.
        p.presets = {
            {"Tape warmth",
             "Rounds the peaks and a little treble, for a mix or a bus",
             {{"drive", 7}, {"even", 10}, {"high_cut", 16000}}},
            {"Tube preamp",
             "Strong second harmonic, for vocals and bass that sound thin",
             {{"drive", 11}, {"even", 60}, {"high_cut", 14000}}},
            {"Bass on small speakers",
             "Adds harmonics above 150 Hz, where phones can play them",
             {{"drive", 20}, {"even", 50}, {"low_cut", 150}, {"high_cut", 4000}, {"mix", 40}}},
            {"Drum crunch",
             "Hard clipping mixed under the clean drums",
             {{"shape", "Hard"}, {"drive", 22}, {"low_cut", 80}, {"high_cut", 9000}, {"mix", 35}}},
            {"Peak clipper",
             "Cuts only what goes above -3 dB, transparent on short drum hits",
             {{"shape", "Hard"}, {"drive", 3}, {"match", false}, {"output", -3}}},
            {"Fuzz",
             "Nearly a square wave, with the harsh top removed",
             {{"shape", "Hard"}, {"drive", 38}, {"even", 25}, {"low_cut", 60}, {"high_cut", 4500}, {"output", -3}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<SaturatorProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<SaturatorGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::saturator
