// SPDX-License-Identifier: MIT
// Turns the hits in a recording into MIDI notes, for example to put a sampled drum under a real one.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::trigger {

namespace {

enum Id : uint32_t {
    kThreshold = 1,
    kJump,
    kLook,
    kPause,
    kLowCut,
    kHighCut,
    kListen,
    kKey,
    kChannel,
    kLength,
    kSoftest,
    kLoudest,
    kFull,
    kThrough
};

class TriggerProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (BandLimiter& f : filters_) f.prepare(sampleRate);
        fall_ = smoothingCoefficient(20.0, sampleRate);
        background_ = smoothingCoefficient(30.0, sampleRate);
        for (Smoothed* s : {&through_, &listen_}) s->prepare(sampleRate, 5.0);
    }

    void reset() override {
        for (BandLimiter& f : filters_) f.reset();
        level_ = usual_ = highest_ = 0.0f;
        look_ = pause_ = sounding_ = 0;
        looking_ = false;
        note_ = {};
        update();
        through_.snap();
        listen_.snap();
        telemetry_.setMeter(0, -120.0f);
    }

    // Long enough for the last note to end.
    uint32_t tail() const override {
        return msToSamples(params_.get(kLook) + params_.get(kLength) + 10.0, sampleRate_);
    }

    void process(const AudioBlock& block) override {
        update();
        for (BandLimiter& f : filters_) f.set(params_.get(kLowCut), params_.get(kHighCut));
        const float threshold = params_.gain(kThreshold), jump = dbToGain(params_.getf(kJump));
        const auto look = static_cast<uint32_t>(params_.get(kLook) * 0.001 * sampleRate_);
        const auto pause = static_cast<uint32_t>(params_.get(kPause) * 0.001 * sampleRate_);
        float loudest = 0.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float inLeft = block.in[0][i], inRight = block.in[1][i];
            float left = inLeft, right = inRight;
            for (BandLimiter& f : filters_) f.process(left, right);
            const float now = std::max(std::fabs(left), std::fabs(right));
            // The level rises at once and falls slowly enough to bridge the waves of low notes. What is usual follows
            // behind, so a hit is a level well above what was there before, even while the last one still rings.
            level_ = std::max(now, level_ - fall_ * level_);
            if (sounding_ > 0 && --sounding_ == 0) release(i);
            if (pause_ > 0) --pause_;
            if (!looking_ && pause_ == 0 && level_ >= threshold && level_ >= jump * usual_) {
                looking_ = true;
                look_ = look;
                highest_ = 0.0f;
            }
            if (looking_) {
                highest_ = std::max(highest_, level_);
                if (look_ == 0) {
                    looking_ = false;
                    pause_ = pause;
                    usual_ = highest_;
                    play(highest_, i);
                } else {
                    --look_;
                }
            } else {
                usual_ += background_ * (level_ - usual_);
            }
            loudest = std::max(loudest, level_);

            const float listen = listen_.next(), through = through_.next();
            block.out[0][i] = through * inLeft + listen * (left - through * inLeft);
            block.out[1][i] = through * inRight + listen * (right - through * inRight);
        }
        telemetry_.setMeter(0, gainToDb(loudest));
        telemetry_.setMeter(1, static_cast<float>(count_ % 4096));
    }

private:
    void update() {
        through_.setTarget(params_.on(kThrough) ? 1.0f : 0.0f);
        listen_.setTarget(params_.on(kListen) ? 1.0f : 0.0f);
    }

    // From the threshold to the level that counts as full, evenly in decibels.
    int velocity(float level) const {
        const double low = params_.get(kThreshold), high = std::max(low + 1.0, params_.get(kFull));
        const double part = std::clamp((static_cast<double>(gainToDb(level)) - low) / (high - low), 0.0, 1.0);
        const double softest = params_.get(kSoftest), loudest = params_.get(kLoudest);
        return std::clamp(static_cast<int>(std::lround(softest + part * (loudest - softest))), 1, 127);
    }

    void play(float level, uint32_t frame) {
        if (sounding_ > 0) release(frame);
        note_ = MidiMessage::noteOn(params_.geti(kChannel) - 1, params_.geti(kKey), velocity(level));
        if (midiOut_ != nullptr) midiOut_->send(note_, frame);
        sounding_ = std::max(1u, msToSamples(params_.get(kLength), sampleRate_));
        ++count_;
    }

    void release(uint32_t frame) {
        sounding_ = 0;
        if (midiOut_ != nullptr) midiOut_->send(MidiMessage::noteOff(note_.channel(), note_.data1), frame);
    }

    double sampleRate_ = 48000.0;
    BandLimiter filters_[2];  // Two in a row, for 24 dB per octave: enough to tell the drums of a kit apart.
    float level_ = 0.0f, usual_ = 0.0f, highest_ = 0.0f, fall_ = 1.0f, background_ = 1.0f;
    uint32_t look_ = 0, pause_ = 0, sounding_ = 0, count_ = 0;
    bool looking_ = false;
    MidiMessage note_;
    Smoothed through_, listen_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.trigger";
        p.name = "Beleth Trigger";
        p.description = "Turns the hits in a recording into MIDI notes";
        p.notesOut = true;
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_NOTE_DETECTOR};
        p.params = {
            level(kThreshold, "threshold", "Threshold", -60.0, 0.0, -24.0),
            decibels(kJump, "jump", "Jumps up by", 1.0, 24.0, 6.0),
            milliseconds(kLook, "look", "Finds peak in", 0.0, 10.0, 2.0),
            milliseconds(kPause, "pause", "Shortest gap", 10.0, 500.0, 60.0),
            hertz(kLowCut, "low_cut", "Low cut", 20.0, 10000.0, 20.0),
            hertz(kHighCut, "high_cut", "High cut", 50.0, 20000.0, 20000.0),
            toggle(kListen, "listen", "Hear filtered", false),
            keyNumber(kKey, "key", "Key", 60),
            integer(kChannel, "channel", "Channel", 1, 16, 1),
            milliseconds(kLength, "length", "Note length", 5.0, 2000.0, 100.0),
            integer(kSoftest, "softest", "Softest", 1, 127, 30),
            integer(kLoudest, "loudest", "Loudest", 1, 127, 127),
            decibels(kFull, "full", "Loudest at", -40.0, 0.0, -3.0),
            toggle(kThrough, "through", "Pass the audio", true),
        };
        p.presets = {
            {"Kick",
             "Hears only the lows, so snare and cymbals are ignored",
             {{"key", "C2"}, {"high_cut", 100}, {"threshold", -20}, {"pause", 90}, {"look", 4}}},
            {"Snare",
             "Between the kick and the hats",
             {{"key", "D2"}, {"low_cut", 200}, {"high_cut", 4000}, {"threshold", -18}, {"pause", 60}, {"jump", 8}}},
            {"Hi-hat",
             "Only the highest range, with room for fast patterns",
             {{"key", "F#2"}, {"low_cut", 7000}, {"threshold", -36}, {"pause", 45}, {"look", 1}, {"length", 40}}},
            {"Tom",
             "Waits out the long ring of a drum",
             {{"key", "A2"}, {"low_cut", 70}, {"high_cut", 400}, {"pause", 120}, {"look", 4}, {"jump", 8}}},
            {"Any hit, even level",
             "Follows only the rhythm: every note is equally loud",
             {{"softest", 100}, {"loudest", 100}}},
            {"Silent, notes only", "Mutes the recording, to replace it with an instrument", {{"through", 0}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<TriggerProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<HistoryGraph>(kThreshold, HistoryGraph::Notes{}); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::trigger
