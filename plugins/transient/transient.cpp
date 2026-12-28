// SPDX-License-Identifier: MIT
// Makes attacks and sustain louder or softer. It compares fast and slow followers of the level, so it works the same
// for loud and quiet notes and needs no threshold.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::transient {

namespace {

enum Id : uint32_t { kAttack = 1, kSustain, kLength, kMix, kOutput };
// The followers have to be this far apart for the full amount.
constexpr float kFullDb = 9.0f;

class TransientProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        smooth_ = smoothingCoefficient(0.7, sampleRate);
        fall_ = smoothingCoefficient(12.0, sampleRate);
        bucketSize_ = msToSamples(10.0, sampleRate);
        for (Smoothed* s : {&attack_, &sustain_, &mix_, &output_}) s->prepare(sampleRate);
    }

    void reset() override {
        level_ = slowRise_ = slowFall_ = bucket_ = lastBucket_ = kFloor;
        bucketFill_ = 0;
        gain_ = 0.0f;
        update();
        for (Smoothed* s : {&attack_, &sustain_, &mix_, &output_}) s->snap();
    }

    void process(const AudioBlock& block) override {
        update();
        const double length = params_.get(kLength);
        const float rise = smoothingCoefficient(length, sampleRate_);
        const float hold = smoothingCoefficient(length * 10.0, sampleRate_);
        float loudest = 0.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float left = block.in[0][i], right = block.in[1][i];
            const float peak = std::max(std::fabs(left), std::fabs(right));
            // Works in decibels. The floor keeps the noise between notes out of it, and looking at the highest peak of
            // the last 10 to 20 ms keeps the waves of a bass note from counting as attacks.
            bucket_ = std::max(bucket_, gainToDb(peak));
            const float now = std::max(bucket_, lastBucket_);
            if (++bucketFill_ >= bucketSize_) {
                lastBucket_ = std::exchange(bucket_, kFloor);
                bucketFill_ = 0;
            }
            level_ = std::max(now, level_ + fall_ * (now - level_));
            slowRise_ = std::min(level_, slowRise_ + rise * (level_ - slowRise_));
            slowFall_ = std::max(level_, slowFall_ + hold * (level_ - slowFall_));
            const float attacking = std::min(1.0f, (level_ - slowRise_) / kFullDb);
            const float ringing = std::min(1.0f, (slowFall_ - level_) / kFullDb);
            const float wanted = attack_.next() * attacking + sustain_.next() * ringing;
            gain_ += smooth_ * (wanted - gain_);

            const float gain = output_.next() * (1.0f + mix_.next() * (dbToGain(gain_) - 1.0f));
            block.out[0][i] = gain * left;
            block.out[1][i] = gain * right;
            loudest = std::max(loudest, peak);
        }
        telemetry_.setMeter(0, gainToDb(loudest));
        telemetry_.setMeter(1, gain_);
    }

private:
    static constexpr float kFloor = -60.0f;

    void update() {
        attack_.setTarget(params_.getf(kAttack));
        sustain_.setTarget(params_.getf(kSustain));
        mix_.setTarget(params_.getf(kMix) * 0.01f);
        output_.setTarget(params_.gain(kOutput));
    }

    double sampleRate_ = 48000.0;
    uint32_t bucketSize_ = 1, bucketFill_ = 0;
    float smooth_ = 1.0f, fall_ = 1.0f, level_ = kFloor, slowRise_ = kFloor, slowFall_ = kFloor, gain_ = 0.0f;
    float bucket_ = kFloor, lastBucket_ = kFloor;
    Smoothed attack_, sustain_, mix_, output_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.transient";
        p.name = "Beleth Transient";
        p.description = "Makes attacks and sustain louder or softer";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_TRANSIENT_SHAPER};
        p.params = {
            decibels(kAttack, "attack", "Attack", -15.0, 15.0, 0.0),
            decibels(kSustain, "sustain", "Sustain", -24.0, 24.0, 0.0),
            milliseconds(kLength, "length", "Attack length", 3.0, 150.0, 25.0),
            percent(kMix, "mix", "Mix", 0.0, 100.0, 100.0),
            decibels(kOutput, "output", "Output", -12.0, 12.0, 0.0),
        };
        p.presets = {
            {"More punch", "Louder hits for drums that sit too far back", {{"attack", 6}, {"output", -2}}},
            {"Dry the room",
             "Turns down what rings between the hits, such as room and spill",
             {{"sustain", -14}, {"length", 30}}},
            {"More room", "Brings the ringing up without a reverb", {{"attack", -2}, {"sustain", 9}, {"output", -3}}},
            {"Snappy snare",
             "Short crack up, tail down",
             {{"attack", 8}, {"sustain", -6}, {"length", 12}, {"output", -2}}},
            {"Softer pick", "Takes the click off picked guitar and slap bass", {{"attack", -7}, {"length", 15}}},
            {"Longer bass drum",
             "Holds the low note after the click",
             {{"sustain", 10}, {"length", 60}, {"output", -2}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<TransientProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<HistoryGraph>(-1, 24.0f); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::transient
