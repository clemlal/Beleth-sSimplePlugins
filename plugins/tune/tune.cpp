// SPDX-License-Identifier: MIT
// Tuner, and pitch correction for one voice or instrument. The sound is read faster or slower from a short delay,
// which jumps by exactly one period of the note whenever it would run out.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/core/scales.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/pitch_detector.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::tune {

namespace {

enum Id : uint32_t { kCorrect = 1, kRange, kReference, kScale, kRoot, kSpeed, kAmount, kMute };
enum Reading : size_t { kPitch, kTarget };

struct Range {
    const char* name;
    double lowest, highest;
};
// The lowest note decides how much delay the correction needs.
constexpr Range kRanges[] = {{"High", 150.0, 1600.0}, {"Middle", 75.0, 1000.0}, {"Low", 35.0, 500.0}};

constexpr double kFadeMs = 4.0;

uint32_t longestPeriod(int range, double sampleRate) {
    return static_cast<uint32_t>(std::ceil(sampleRate / kRanges[range].lowest));
}

double nearestNote(double note, uint16_t scale, int root) {
    const int middle = static_cast<int>(std::lround(note));
    double best = note, distance = 1e9;
    for (int key = middle - 12; key <= middle + 12; ++key)
        if (inScale(scale, root, key) && std::fabs(key - note) < distance) {
            distance = std::fabs(key - note);
            best = key;
        }
    return best;
}

class TuneProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        range_ = params_.geti(kRange);
        const Range& range = kRanges[range_];
        detector_.prepare(sampleRate, range.lowest, range.highest);
        hop_ = msToSamples(5.0, sampleRate);
        fadeLength_ = msToSamples(kFadeMs, sampleRate);
        // Room for the delay to wander half a period to each side, and to fade.
        middle_ = static_cast<double>(longestPeriod(range_, sampleRate)) * 0.5 + fadeLength_ + 4.0;
        for (DelayLine& line : lines_) line.prepare(static_cast<uint32_t>(3.0 * middle_) + 8);
        mute_.prepare(sampleRate);
    }

    void reset() override {
        detector_.reset();
        for (DelayLine& line : lines_) line.reset();
        delay_ = from_ = middle_;
        fade_ = 1.0;
        period_ = shift_ = 0.0;
        sinceDetection_ = 0;
        unsure_ = 0;
        mute_.setTarget(params_.on(kMute) ? 0.0f : 1.0f);
        mute_.snap();
        telemetry_.setMeter(kPitch, 0.0f);
        telemetry_.setMeter(kTarget, 0.0f);
    }

    uint32_t latency(double sampleRate) const override {
        if (!params_.on(kCorrect)) return 0;
        return static_cast<uint32_t>(static_cast<double>(longestPeriod(params_.geti(kRange), sampleRate)) * 0.5) +
               msToSamples(kFadeMs, sampleRate) + 4;
    }
    uint32_t tail() const override { return latency(sampleRate_); }

    void process(const AudioBlock& block) override {
        const bool correct = params_.on(kCorrect);
        mute_.setTarget(params_.on(kMute) ? 0.0f : 1.0f);
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float in[2] = {block.in[0][i], block.in[1][i]};
            detector_.push(0.5f * (in[0] + in[1]));
            if (++sinceDetection_ >= hop_) {
                sinceDetection_ = 0;
                detect();
            }
            for (int c = 0; c < 2; ++c) lines_[c].push(in[c]);
            const float mute = mute_.next();
            if (!correct) {
                for (int c = 0; c < 2; ++c) block.out[c][i] = mute * in[c];
                continue;
            }
            advance();
            for (int c = 0; c < 2; ++c) {
                float sample = lines_[c].readCubic(static_cast<float>(delay_));
                if (fade_ < 1.0) {
                    const float old = lines_[c].readCubic(static_cast<float>(from_));
                    sample = old + static_cast<float>(fade_) * (sample - old);
                }
                block.out[c][i] = mute * sample;
            }
        }
    }

private:
    void detect() {
        const PitchDetector::Result found = detector_.detect();
        const double a4 = params_.get(kReference);
        if (found.clarity < 0.85) {
            // Breath and consonants have no pitch. A single doubtful moment does not end the note.
            if (++unsure_ > 3) {
                period_ = 0.0;
                wanted_ = 0.0;
                telemetry_.setMeter(kPitch, 0.0f);
            }
            glide_ = smoothingStep(30.0);
            return;
        }
        unsure_ = 0;
        const bool newNote = period_ <= 0.0;
        period_ = found.period;
        const double note = 69.0 + 12.0 * std::log2(sampleRate_ / found.period / a4);
        const double target = nearestNote(note, kScales[params_.geti(kScale)].keys, params_.geti(kRoot));
        wanted_ = (target - note) * params_.get(kAmount) * 0.01;
        glide_ = smoothingStep(params_.get(kSpeed));
        if (newNote && params_.get(kSpeed) < 1.0) shift_ = wanted_;
        telemetry_.setMeter(kPitch, static_cast<float>(note));
        telemetry_.setMeter(kTarget, static_cast<float>(target));
    }
    double smoothingStep(double ms) const { return static_cast<double>(smoothingCoefficient(ms, sampleRate_)); }

    // Moves the reading position on by one sample.
    void advance() {
        shift_ += glide_ * (wanted_ - shift_);
        const double ratio = std::exp2(shift_ / 12.0);
        delay_ += 1.0 - ratio;
        from_ += 1.0 - ratio;
        fade_ = std::min(1.0, fade_ + 1.0 / fadeLength_);
        if (fade_ < 1.0) return;
        const double jump = period_ > 0.0 ? period_ : fallbackJump();
        if (std::fabs(delay_ - middle_) <= 0.5 * jump) return;
        from_ = delay_;
        delay_ += delay_ < middle_ ? jump : -jump;
        fade_ = 0.0;
    }
    // Without a pitch any jump will do, as long as the delay stays inside its line.
    double fallbackJump() const { return middle_ - fadeLength_ - 4.0; }

    double sampleRate_ = 48000.0;
    PitchDetector detector_;
    DelayLine lines_[2];
    int range_ = 1, unsure_ = 0;
    uint32_t hop_ = 240, sinceDetection_ = 0, fadeLength_ = 1;
    double middle_ = 0.0, delay_ = 0.0, from_ = 0.0, fade_ = 1.0;
    double period_ = 0.0, wanted_ = 0.0, shift_ = 0.0, glide_ = 1.0;
    Smoothed mute_;
};

// A tuner on top, and the last seconds of the melody below.
class TuneGraph final : public Graph {
public:
    float height() const override { return 190.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const float pitch = pitch_[(position_ + kLength - 1) % kLength];
        const bool heard = pitch > 0.0f;
        const float nearest = std::round(shownPitch_), cents = 100.0f * (shownPitch_ - nearest);
        const Rect top = {area.x, area.y, area.w, 74.0f};
        const bool inTune = heard && std::fabs(cents) < 5.0f;
        canvas.text(top.x + 14.0f, top.y + 30.0f, shownPitch_ > 0.0f ? keyName(static_cast<int>(nearest)) : "-", 30.0f,
                    heard ? inTune ? theme::accent : theme::text : theme::track, Align::Left, true);
        const Rect dial = {top.x + 96.0f, top.y, top.w - 120.0f, top.h};
        for (int c = -50; c <= 50; c += 10) {
            const float x = dial.centerX() + dial.w * static_cast<float>(c) / 100.0f;
            const float length = c == 0 ? 22.0f : c % 50 == 0 ? 14.0f : 8.0f;
            canvas.fillRect({x - 0.5f, top.y + 30.0f - length * 0.5f, 1.0f, length},
                            c == 0 ? theme::text : theme::level);
            if (c % 50 == 0) canvas.text(x, top.y + 56.0f, std::to_string(c), 9.0f, theme::muted, Align::Center);
        }
        if (heard)
            canvas.fillRect({dial.centerX() + dial.w * cents / 100.0f - 2.0f, top.y + 16.0f, 4.0f, 28.0f},
                            inTune ? theme::accent : theme::warning, 2.0f);

        const Rect plot = {area.x, area.y + top.h, area.w, area.h - top.h};
        canvas.fillRect({plot.x, plot.y - 0.5f, plot.w, 1.0f}, theme::track);
        const float middle = shownPitch_ > 0.0f ? center_ : 60.0f, span = 14.0f;
        const auto y = [&](float note) { return plot.centerY() - plot.h * (note - middle) / span; };
        for (int key = static_cast<int>(middle) - 7; key <= static_cast<int>(middle) + 7; ++key) {
            const float line = y(static_cast<float>(key));
            if (line < plot.y + 6.0f || line > plot.bottom() - 3.0f) continue;
            const bool natural = ((0xAB5 >> (key % 12)) & 1) != 0;
            canvas.fillRect({plot.x, line - 0.5f, plot.w, 1.0f}, theme::grid);
            if (natural) canvas.text(plot.right() - 4.0f, line, keyName(key), 8.0f, theme::muted, Align::Right);
        }
        const bool correct = context.params.on(kCorrect);
        for (const bool target : {true, false}) {
            if (target && !correct) continue;
            std::vector<Point> run;
            const auto finish = [&] {
                if (run.size() > 1) canvas.polyline(run, target ? theme::accent : theme::level, target ? 2.0f : 1.4f);
                run.clear();
            };
            for (size_t i = 0; i < kLength; ++i) {
                const size_t slot = (position_ + i) % kLength;
                const float note = pitch_[slot] > 0.0f ? target ? target_[slot] : pitch_[slot] : 0.0f;
                const float at = note > 0.0f ? y(note) : 0.0f;
                if (note <= 0.0f || at < plot.y + 1.0f || at > plot.bottom() - 1.0f)
                    finish();
                else
                    run.push_back({plot.x + (plot.w - 22.0f) * static_cast<float>(i) / (kLength - 1), at});
            }
            finish();
        }
    }

    bool tick(GraphContext& context) override {
        const float pitch = context.telemetry.meter(kPitch);
        pitch_[position_] = pitch;
        target_[position_] = context.telemetry.meter(kTarget);
        position_ = (position_ + 1) % kLength;
        idle_ = pitch > 0.0f ? 0 : idle_ + 1;
        if (pitch > 0.0f) {
            // Calms the needle without making it slow to reach a new note.
            shownPitch_ = std::fabs(pitch - shownPitch_) > 0.8f ? pitch : shownPitch_ + 0.25f * (pitch - shownPitch_);
            if (center_ <= 0.0f || std::fabs(pitch - center_) > 5.0f) center_ = pitch;
        }
        return idle_ <= kLength;
    }

private:
    static constexpr size_t kLength = 240;
    std::array<float, kLength> pitch_{}, target_{};
    size_t position_ = 0, idle_ = kLength + 1;
    float shownPitch_ = 0.0f, center_ = 0.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.tune";
        p.name = "Beleth Tune";
        p.description = "Tuner, and pitch correction for one voice";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_PITCH_CORRECTION,
                      CLAP_PLUGIN_FEATURE_ANALYZER};
        std::vector<std::string> ranges;
        for (const Range& r : kRanges) ranges.push_back(r.name);
        p.params = {
            toggle(kCorrect, "correct", "Correct", false),
            choice(kRange, "range", "Range", ranges, 1),
            hertz(kReference, "reference", "Concert pitch", 415.0, 466.0, 440.0),
            choice(kScale, "scale", "Scale", scaleNames(), 0),
            choice(kRoot, "root", "Root", pitchClassNames(), 0),
            milliseconds(kSpeed, "speed", "Time to correct", 0.0, 500.0, 60.0),
            percent(kAmount, "amount", "Amount", 0.0, 100.0, 100.0),
            toggle(kMute, "mute", "Mute the sound", false),
        };
        p.presets = {
            {"Silent tuner",
             "To tune between songs without being heard",
             {{"correct", false}, {"mute", true}, {"range", "Low"}}},
            {"Natural vocal",
             "Slow enough to leave vibrato and slides alone",
             {{"correct", true}, {"speed", 120}, {"amount", 80}}},
            {"Tight vocal", "Clearly in tune, for modern pop", {{"correct", true}, {"speed", 25}}},
            {"Robot steps", "Jumps from note to note, the famous effect", {{"correct", true}, {"speed", 0}}},
            {"Bass guitar",
             "Fretless and fretted, down to a low C#",
             {{"correct", true}, {"range", "Low"}, {"speed", 80}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<TuneProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<TuneGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::tune
