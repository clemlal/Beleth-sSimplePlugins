// SPDX-License-Identifier: MIT
// Four independent delay taps, in milliseconds or note lengths.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::echo {

namespace {

constexpr uint32_t kTaps = 4;
constexpr double kMaxSeconds = 4.0;
enum Id : uint32_t { kDry = 1, kWet, kLowCut, kHighCut };
enum TapId : uint32_t { kOn, kMode, kTime, kNote, kFeedback, kLevel, kPan };
constexpr uint32_t tapParam(uint32_t tap, TapId id) { return 100 * (tap + 1) + id; }

struct NoteLength {
    const char* name;
    double beats;
};
constexpr NoteLength kNotes[] = {{"1/32", 0.125},      {"1/16 T", 1.0 / 6.0}, {"1/16", 0.25},     {"1/16 D", 0.375},
                                 {"1/8 T", 1.0 / 3.0}, {"1/8", 0.5},          {"1/8 D", 0.75},    {"1/4 T", 2.0 / 3.0},
                                 {"1/4", 1.0},         {"1/4 D", 1.5},        {"1/2 T", 4.0 / 3}, {"1/2", 2.0},
                                 {"1/2 D", 3.0},       {"1 bar", 4.0}};

double tapSeconds(const ParamStore& params, uint32_t tap, double tempo) {
    const double seconds = params.on(tapParam(tap, kMode))
                               ? kNotes[params.geti(tapParam(tap, kNote))].beats * 60.0 / tempo
                               : params.get(tapParam(tap, kTime)) * 0.001;
    return std::min(seconds, kMaxSeconds);
}

class Tap {
public:
    void prepare(double sampleRate) {
        for (DelayLine& line : lines_) line.prepare(static_cast<uint32_t>(kMaxSeconds * sampleRate) + 1);
        filter_.prepare(sampleRate);
        fadeStep_ = static_cast<float>(1.0 / (0.03 * sampleRate));
        for (Smoothed* s : {&feedback_, &left_, &right_}) s->prepare(sampleRate);
    }
    void reset() {
        for (DelayLine& line : lines_) line.reset();
        filter_.reset();
        current_ = next_ = wanted_;
        fade_ = 1.0f;
        for (Smoothed* s : {&feedback_, &left_, &right_}) s->snap();
    }
    void set(uint32_t delay, float feedback, float level, float pan, double lowCut, double highCut) {
        wanted_ = std::max(1u, delay);
        feedback_.setTarget(feedback);
        left_.setTarget(level * std::min(1.0f, 1.0f - pan));
        right_.setTarget(level * std::min(1.0f, 1.0f + pan));
        filter_.set(lowCut, highCut);
    }
    void process(float inLeft, float inRight, float& wetLeft, float& wetRight) {
        // Changing the time crossfades between two read positions, so there is no pitch slide and no click.
        if (fade_ >= 1.0f && wanted_ != next_) {
            current_ = next_;
            next_ = wanted_;
            fade_ = 0.0f;
        }
        fade_ = std::min(1.0f, fade_ + fadeStep_);
        float delayed[2];
        for (int c = 0; c < 2; ++c) {
            const float from = lines_[c].read(current_ - 1), to = lines_[c].read(next_ - 1);
            delayed[c] = from + fade_ * (to - from);
        }
        filter_.process(delayed[0], delayed[1]);
        const float feedback = feedback_.next();
        lines_[0].push(inLeft + feedback * delayed[0]);
        lines_[1].push(inRight + feedback * delayed[1]);
        wetLeft += left_.next() * delayed[0];
        wetRight += right_.next() * delayed[1];
    }

private:
    DelayLine lines_[2];
    BandLimiter filter_;
    uint32_t current_ = 1, next_ = 1, wanted_ = 1;
    float fade_ = 1.0f, fadeStep_ = 1.0f;
    Smoothed feedback_, left_, right_;
};

class EchoProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (Tap& tap : taps_) tap.prepare(sampleRate);
        dry_.prepare(sampleRate);
        wet_.prepare(sampleRate);
    }

    void reset() override {
        update();
        for (Tap& tap : taps_) tap.reset();
        dry_.snap();
        wet_.snap();
    }

    uint32_t tail() const override {
        double longest = 0.0;
        for (uint32_t t = 0; t < kTaps; ++t) {
            if (!params_.on(tapParam(t, kOn))) continue;
            const double feedback = params_.get(tapParam(t, kFeedback)) * 0.01;
            // Number of repeats until 60 dB down.
            const double repeats = feedback < 0.001 ? 1.0 : 1.0 + std::log(0.001) / std::log(feedback);
            longest = std::max(longest, repeats * tapSeconds(params_, t, tempo_));
        }
        return static_cast<uint32_t>(std::min(longest, 60.0) * sampleRate_);
    }

    void process(const AudioBlock& block) override {
        tempo_ = block.tempo;
        update();
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float left = block.in[0][i], right = block.in[1][i];
            float wetLeft = 0.0f, wetRight = 0.0f;
            for (Tap& tap : taps_) tap.process(left, right, wetLeft, wetRight);
            const float dry = dry_.next(), wet = wet_.next();
            block.out[0][i] = dry * left + wet * wetLeft;
            block.out[1][i] = dry * right + wet * wetRight;
        }
    }

private:
    void update() {
        dry_.setTarget(params_.gain(kDry));
        wet_.setTarget(params_.gain(kWet));
        for (uint32_t t = 0; t < kTaps; ++t) {
            const bool on = params_.on(tapParam(t, kOn));
            taps_[t].set(static_cast<uint32_t>(std::lround(tapSeconds(params_, t, tempo_) * sampleRate_)),
                         on ? params_.getf(tapParam(t, kFeedback)) * 0.01f : 0.0f,
                         on ? params_.gain(tapParam(t, kLevel)) : 0.0f, params_.getf(tapParam(t, kPan)) * 0.01f,
                         params_.get(kLowCut), params_.get(kHighCut));
        }
    }

    double sampleRate_ = 48000.0, tempo_ = 120.0;
    Tap taps_[kTaps];
    Smoothed dry_, wet_;
};

// Shows when each repeat arrives and how loud it is.
class EchoGraph final : public Graph {
public:
    float height() const override { return 100.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        constexpr double kSpan = 2.0;
        for (int half = 1; half < 4; ++half) {
            const float x = area.x + area.w * static_cast<float>(half) / 4.0f;
            canvas.fillRect({x - 0.5f, area.y, 1.0f, area.h}, theme::grid);
            canvas.text(x + 3.0f, area.bottom() - 7.0f, std::to_string(half * 500) + " ms", 9.0f, theme::muted);
        }
        const float middle = area.centerY();
        canvas.fillRect({area.x, middle - 0.5f, area.w, 1.0f}, theme::grid);
        for (uint32_t t = 0; t < kTaps; ++t) {
            if (!context.params.on(tapParam(t, kOn))) continue;
            const double seconds = std::max(0.001, tapSeconds(context.params, t, 120.0));
            const float feedback = context.params.getf(tapParam(t, kFeedback)) * 0.01f;
            const float pan = context.params.getf(tapParam(t, kPan)) * 0.01f;
            const bool selected = static_cast<int>(t) == context.page;
            float gain = context.params.gain(tapParam(t, kLevel));
            for (int repeat = 1; repeat <= 64 && gain > 0.01f && repeat * seconds < kSpan; ++repeat, gain *= feedback) {
                const float x = area.x + area.w * static_cast<float>(repeat * seconds / kSpan);
                const float up = std::min(1.0f, gain * std::min(1.0f, 1.0f - pan)) * (area.h * 0.5f - 12.0f);
                const float down = std::min(1.0f, gain * std::min(1.0f, 1.0f + pan)) * (area.h * 0.5f - 12.0f);
                canvas.fillRect({x - 1.5f, middle - up, 3.0f, up + down}, selected ? theme::accent : theme::level,
                                1.5f);
            }
        }
        canvas.text(area.x + 6.0f, area.y + 9.0f, "L", 9.0f, theme::muted);
        canvas.text(area.x + 6.0f, area.bottom() - 9.0f, "R", 9.0f, theme::muted);
    }
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.echo";
        p.name = "Beleth Echo";
        p.description = "Four-tap stereo delay with tempo sync";
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_DELAY};
        std::vector<std::string> notes;
        for (const NoteLength& n : kNotes) notes.push_back(n.name);
        const double times[kTaps] = {350.0, 250.0, 500.0, 700.0};
        for (uint32_t t = 0; t < kTaps; ++t) {
            const std::string number = std::to_string(t + 1), key = "tap" + number + "_", page = "Tap " + number;
            const auto id = [t](TapId i) { return tapParam(t, i); };
            for (ParamInfo param : {
                     toggle(id(kOn), "on", "On", t == 0),
                     choice(id(kMode), "sync", "Time in", {"ms", "Notes"}, 0),
                     milliseconds(id(kTime), "time", "Time", 1.0, 2000.0, times[t]),
                     choice(id(kNote), "note", "Note length", notes, 8),
                     percent(id(kFeedback), "feedback", "Feedback", 0.0, 98.0, 30.0),
                     level(id(kLevel), "level", "Level", -60.0, 6.0, 0.0),
                     linear(id(kPan), "pan", "Balance", -100.0, 100.0, 0.0, Unit::None),
                 }) {
                param.key = key + param.key;
                p.params.push_back(onPage(page, param));
            }
        }
        p.params.push_back(level(kDry, "dry", "Dry", -60.0, 6.0, 0.0));
        p.params.push_back(level(kWet, "wet", "Wet", -60.0, 6.0, -8.0));
        p.params.push_back(hertz(kLowCut, "low_cut", "Low cut", 20.0, 2000.0, 20.0));
        p.params.push_back(hertz(kHighCut, "high_cut", "High cut", 500.0, 20000.0, 20000.0));
        // Repeats lose treble and bass like they do in air and on tape, which keeps them behind the original.
        const auto bounce = [](const std::string& tap, const char* note, double levelDb, double pan) {
            return std::vector<Setting>{{tap + "_on", true},    {tap + "_sync", "Notes"},  {tap + "_note", note},
                                        {tap + "_feedback", 0}, {tap + "_level", levelDb}, {tap + "_pan", pan}};
        };
        std::vector<Setting> pingPong = {{"wet", -7}, {"low_cut", 200}, {"high_cut", 6000}};
        for (const auto& tap : {bounce("tap1", "1/8", 0, -80), bounce("tap2", "1/4", -5, 80),
                                bounce("tap3", "1/4 D", -10, -80), bounce("tap4", "1/2", -15, 80)})
            pingPong.insert(pingPong.end(), tap.begin(), tap.end());
        p.presets = {
            {"Slapback",
             "One repeat after 110 ms: size without a tail",
             {{"tap1_time", 110}, {"tap1_feedback", 0}, {"wet", -9}, {"low_cut", 150}, {"high_cut", 5000}}},
            {"Doubler",
             "Two repeats under 35 ms, heard as width instead of echo",
             {{"tap1_time", 17},
              {"tap1_feedback", 0},
              {"tap1_pan", -100},
              {"tap2_on", true},
              {"tap2_time", 26},
              {"tap2_feedback", 0},
              {"tap2_pan", 100},
              {"wet", -6},
              {"low_cut", 200}}},
            {"Quarter notes",
             "Falls on the beat, so it hides behind the rhythm",
             {{"tap1_sync", "Notes"},
              {"tap1_note", "1/4"},
              {"tap1_feedback", 35},
              {"wet", -12},
              {"low_cut", 200},
              {"high_cut", 4500}}},
            {"Dotted eighths",
             "Falls between the beats, so it adds movement",
             {{"tap1_sync", "Notes"},
              {"tap1_note", "1/8 D"},
              {"tap1_feedback", 35},
              {"wet", -9},
              {"low_cut", 200},
              {"high_cut", 5000}}},
            {"Ping-pong", "Eighths that jump from side to side", pingPong},
            {"Dub",
             "High feedback, darker on every repeat",
             {{"tap1_sync", "Notes"},
              {"tap1_note", "1/4 D"},
              {"tap1_feedback", 72},
              {"wet", -8},
              {"low_cut", 300},
              {"high_cut", 2200}}},
            {"Quarter notes on a send",
             "No dry sound, for an effects bus",
             {{"tap1_sync", "Notes"},
              {"tap1_note", "1/4"},
              {"tap1_feedback", 35},
              {"dry", -60},
              {"wet", 0},
              {"low_cut", 200},
              {"high_cut", 4500}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<EchoProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<EchoGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::echo
