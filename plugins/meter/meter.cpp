// SPDX-License-Identifier: MIT
// Loudness, true peak and stereo correlation. Leaves the sound alone.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/dynamics.hpp"
#include "bsp/dsp/loudness.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::meter {

namespace {

enum Id : uint32_t { kMeasure = 1, kRestart, kTarget, kPeakLimit };
enum Reading : size_t { kMomentary, kShortTerm, kIntegrated, kRange, kPeak, kCorrelation, kSeconds };

class MeterProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        loudness_.prepare(sampleRate);
        smooth_ = static_cast<double>(smoothingCoefficient(300.0, sampleRate));
    }

    void reset() override {
        loudness_.reset();
        for (TruePeakDetector& d : detectors_) d.reset();
        product_ = squareLeft_ = squareRight_ = 0.0;
        peak_ = 0.0f;
        wasPlaying_ = false;
        measuring_ = params_.on(kMeasure);
        publish();
    }

    void process(const AudioBlock& block) override {
        const bool measure = params_.on(kMeasure);
        const bool started = block.playing && !wasPlaying_ && params_.on(kRestart);
        if ((measure && !measuring_) || started) {
            loudness_.restart();
            peak_ = 0.0f;
        }
        measuring_ = measure;
        wasPlaying_ = block.playing;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float left = block.in[0][i], right = block.in[1][i];
            block.out[0][i] = left;
            block.out[1][i] = right;
            const auto l = static_cast<double>(left), r = static_cast<double>(right);
            product_ += smooth_ * (l * r - product_);
            squareLeft_ += smooth_ * (l * l - squareLeft_);
            squareRight_ += smooth_ * (r * r - squareRight_);
            const float peak = std::max(detectors_[0].process(left), detectors_[1].process(right));
            if (!measure) continue;
            peak_ = std::max(peak_, peak);
            loudness_.process(left, right);
        }
        publish();
    }

private:
    void publish() {
        telemetry_.setMeter(kMomentary, loudness_.momentary());
        telemetry_.setMeter(kShortTerm, loudness_.shortTerm());
        telemetry_.setMeter(kIntegrated, loudness_.integrated());
        telemetry_.setMeter(kRange, loudness_.range());
        telemetry_.setMeter(kPeak, gainToDb(peak_));
        const double power = std::sqrt(squareLeft_ * squareRight_);
        telemetry_.setMeter(kCorrelation, power < 1e-9 ? 0.0f : static_cast<float>(product_ / power));
        telemetry_.setMeter(kSeconds, static_cast<float>(loudness_.seconds()));
    }

    LoudnessMeter loudness_;
    TruePeakDetector detectors_[2];
    double smooth_ = 1.0, product_ = 0.0, squareLeft_ = 0.0, squareRight_ = 0.0;
    float peak_ = 0.0f;
    bool measuring_ = true, wasPlaying_ = false;
};

class MeterGraph final : public Graph {
public:
    float height() const override { return 190.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const float target = context.params.getf(kTarget), limit = context.params.getf(kPeakLimit);
        const auto reading = [&](Reading r) { return context.telemetry.meter(r); };
        row_ = area.y + 8.0f;
        bar(canvas, area, "Now", reading(kMomentary), target, " LUFS", theme::level);
        bar(canvas, area, "Last 3 s", reading(kShortTerm), target, " LUFS", theme::level);
        const float whole = reading(kIntegrated);
        bar(canvas, area, "Whole song", whole, target, " LUFS", whole > target + 1.0f ? theme::warning : theme::accent);
        const float peak = reading(kPeak);
        bar(canvas, area, "True peak", peak, limit, " dB", peak > limit ? theme::warning : theme::level);

        const Rect scale = track(area);
        for (int db = -48; db <= 0; db += 12)
            canvas.text(x(scale, static_cast<float>(db)), row_ + 5.0f, std::to_string(db), 9.0f, theme::muted,
                        Align::Center);
        row_ += 18.0f;

        // Left and right alike on the right end, opposite on the left end.
        const float correlation = reading(kCorrelation), middle = row_ + 11.0f;
        canvas.text(area.x + 10.0f, middle, "Left = right", 11.5f, theme::muted);
        canvas.fillRect({scale.x, middle - 5.0f, scale.w, 10.0f}, theme::grid);
        const float end = scale.centerX() + 0.5f * scale.w * std::clamp(correlation, -1.0f, 1.0f);
        canvas.fillRect({std::min(end, scale.centerX()), middle - 5.0f, std::fabs(end - scale.centerX()), 10.0f},
                        correlation < 0.0f ? theme::warning : theme::level);
        canvas.fillRect({scale.centerX() - 0.5f, middle - 7.0f, 1.0f, 14.0f}, theme::muted);
        canvas.text(area.right() - 8.0f, middle, number(correlation * 100.0f, 0) + " %", 11.0f, theme::text,
                    Align::Right);
        row_ += 34.0f;

        const auto seconds = static_cast<int>(reading(kSeconds));
        const std::string rest = std::to_string(seconds % 60);
        canvas.text(area.x + 10.0f, row_,
                    "Range " + number(reading(kRange), 1) + " LU     Measured " + std::to_string(seconds / 60) +
                        (rest.size() < 2 ? ":0" : ":") + rest,
                    11.5f, theme::muted);
        if (whole > -70.0f)
            canvas.text(area.right() - 8.0f, row_, signedNumber(whole - target) + " LU from the target", 11.5f,
                        theme::text, Align::Right);
    }

    bool tick(GraphContext& context) override {
        float sum = 0.0f;
        for (size_t i = 0; i <= kSeconds; ++i) sum += context.telemetry.meter(i) * static_cast<float>(i + 1);
        return std::exchange(shown_, sum) != sum;
    }

private:
    static constexpr float kFloor = -54.0f, kTop = 3.0f;
    static Rect track(Rect area) { return {area.x + 82.0f, area.y, area.w - 164.0f, area.h}; }
    static float x(Rect scale, float db) {
        return scale.x + scale.w * (std::clamp(db, kFloor, kTop) - kFloor) / (kTop - kFloor);
    }
    static std::string number(float value, int decimals) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.*f", decimals, static_cast<double>(value));
        // Some systems write a comma here, depending on what the host has set.
        for (char& c : text)
            if (c == ',') c = '.';
        return std::string(text) == "-0" ? "0" : text;
    }
    static std::string signedNumber(float value) { return (value > 0.0f ? "+" : "") + number(value, 1); }

    void bar(Canvas& canvas, Rect area, const char* name, float value, float mark, const char* unit, Color color) {
        const Rect scale = track(area);
        const float middle = row_ + 11.0f;
        canvas.text(area.x + 10.0f, middle, name, 11.5f, theme::muted);
        canvas.fillRect({scale.x, middle - 6.0f, scale.w, 12.0f}, theme::grid);
        canvas.fillRect({scale.x, middle - 6.0f, x(scale, value) - scale.x, 12.0f}, color);
        canvas.fillRect({x(scale, mark) - 1.0f, middle - 9.0f, 2.0f, 18.0f}, theme::text);
        canvas.text(area.right() - 8.0f, middle, value < -90.0f ? std::string("-") : number(value, 1) + unit, 11.5f,
                    theme::text, Align::Right);
        row_ += 26.0f;
    }

    float row_ = 0.0f, shown_ = 0.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.meter";
        p.name = "Beleth Meter";
        p.description = "Loudness, true peak and stereo correlation";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_ANALYZER, CLAP_PLUGIN_FEATURE_UTILITY};
        p.params = {
            toggle(kMeasure, "measure", "Measure", true),
            choice(kRestart, "restart", "Start again", {"When switched on", "When playing"}, 1),
            linear(kTarget, "target", "Target", -36.0, -6.0, -14.0, Unit::Loudness),
            decibels(kPeakLimit, "peak_limit", "Highest peak", -9.0, 0.0, -1.0),
        };
        p.presets = {
            {"Music streaming",
             "Most services turn louder songs down to about -14 LUFS",
             {{"target", -14}, {"peak_limit", -1}}},
            {"Podcast", "The usual advice for speech in stereo", {{"target", -16}, {"peak_limit", -1}}},
            {"Television, Europe", "EBU R 128", {{"target", -23}, {"peak_limit", -1}}},
            {"Television, America", "ATSC A/85", {{"target", -24}, {"peak_limit", -2}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<MeterProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<MeterGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::meter
