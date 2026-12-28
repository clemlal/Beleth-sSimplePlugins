// SPDX-License-Identifier: MIT
// Noise gate: silences a track while it is below a threshold.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::gate {

namespace {

enum Id : uint32_t {
    kThreshold = 1,
    kHysteresis,
    kAttack,
    kHold,
    kRelease,
    kRange,
    kLookahead,
    kSource,
    kLowCut,
    kHighCut,
    kListen
};
constexpr double kLookaheadMs[] = {0.0, 1.0, 2.0, 5.0, 10.0};

class GateProcessor final : public Processor {
public:
    using Processor::Processor;

    uint32_t latency(double sampleRate) const override {
        return msToSamples(kLookaheadMs[params_.geti(kLookahead)], sampleRate);
    }

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        lookahead_.prepare(latency(sampleRate));
        filter_.prepare(sampleRate);
        envelopeRelease_ = smoothingCoefficient(5.0, sampleRate);
    }

    void reset() override {
        lookahead_.reset();
        filter_.reset();
        envelope_ = 0.0f;
        gain_ = params_.gain(kRange);
        open_ = false;
        holdLeft_ = 0;
    }

    void process(const AudioBlock& block) override {
        const float openLevel = params_.gain(kThreshold);
        const float closeLevel = openLevel * dbToGain(-params_.getf(kHysteresis));
        const float closed = params_.gain(kRange);
        const float attack = smoothingCoefficient(params_.get(kAttack) / 3.0, sampleRate_);
        const float release = smoothingCoefficient(params_.get(kRelease) / 3.0, sampleRate_);
        const uint32_t hold = msToSamples(params_.get(kHold), sampleRate_);
        const bool listen = params_.on(kListen);
        const bool external = params_.on(kSource) && block.side[0] != nullptr;
        filter_.set(params_.get(kLowCut), params_.get(kHighCut));

        float loudest = 0.0f, lowestGain = 1.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            float keyLeft = external ? block.side[0][i] : block.in[0][i];
            float keyRight = external ? block.side[1][i] : block.in[1][i];
            filter_.process(keyLeft, keyRight);

            // A short release bridges the zero crossings of low notes.
            const float level = std::max(std::fabs(keyLeft), std::fabs(keyRight));
            envelope_ = std::max(level, envelope_ + envelopeRelease_ * (level - envelope_));
            if (envelope_ >= openLevel) {
                open_ = true;
                holdLeft_ = hold;
            } else if (envelope_ >= closeLevel && open_) {
                holdLeft_ = hold;
            } else if (holdLeft_ > 0) {
                --holdLeft_;
            } else {
                open_ = false;
            }
            const float target = open_ ? 1.0f : closed;
            gain_ += (target > gain_ ? attack : release) * (target - gain_);

            float left = block.in[0][i], right = block.in[1][i];
            lookahead_.process(left, right);
            block.out[0][i] = listen ? keyLeft : left * gain_;
            block.out[1][i] = listen ? keyRight : right * gain_;
            loudest = std::max(loudest, envelope_);
            lowestGain = std::min(lowestGain, gain_);
        }
        telemetry_.setMeter(0, gainToDb(loudest));
        telemetry_.setMeter(1, gainToDb(lowestGain));
    }

private:
    double sampleRate_ = 48000.0;
    LookaheadDelay lookahead_;
    BandLimiter filter_;
    float envelope_ = 0.0f, envelopeRelease_ = 1.0f, gain_ = 0.0f;
    bool open_ = false;
    uint32_t holdLeft_ = 0;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.gate";
        p.name = "Beleth Gate";
        p.description = "Noise gate with hysteresis, lookahead and sidechain";
        p.sidechain = true;
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_GATE};
        p.params = {
            level(kThreshold, "threshold", "Threshold", -80.0, 0.0, -40.0),
            decibels(kHysteresis, "hysteresis", "Hysteresis", 0.0, 24.0, 4.0),
            milliseconds(kAttack, "attack", "Attack", 0.05, 200.0, 1.0),
            milliseconds(kHold, "hold", "Hold", 0.0, 1000.0, 20.0),
            milliseconds(kRelease, "release", "Release", 1.0, 3000.0, 120.0),
            level(kRange, "range", "Closed level", -80.0, 0.0, -80.0),
            choice(kLookahead, "lookahead", "Lookahead", {"Off", "1 ms", "2 ms", "5 ms", "10 ms"}, 0),
            choice(kSource, "source", "Listen to", {"Track", "Sidechain"}, 0),
            hertz(kLowCut, "key_low_cut", "Key low cut", 20.0, 5000.0, 20.0),
            hertz(kHighCut, "key_high_cut", "Key high cut", 200.0, 20000.0, 20000.0),
            toggle(kListen, "listen", "Hear the key", false),
        };
        // The key filter keeps only the range where the wanted sound is stronger than its neighbours, and the hold time
        // spans at least one cycle of the lowest note so that the gate does not chatter.
        p.presets = {
            {"Kick",
             "Only listens below 200 Hz, so the snare cannot open it",
             {{"threshold", -30},
              {"hysteresis", 6},
              {"attack", 0.5},
              {"hold", 50},
              {"release", 150},
              {"range", -40},
              {"lookahead", "1 ms"},
              {"key_low_cut", 30},
              {"key_high_cut", 200}}},
            {"Snare",
             "Ignores the kick below and most of the hi-hat above",
             {{"threshold", -28},
              {"hysteresis", 6},
              {"attack", 0.2},
              {"hold", 60},
              {"release", 180},
              {"range", -24},
              {"lookahead", "1 ms"},
              {"key_low_cut", 180},
              {"key_high_cut", 4000}}},
            {"Toms",
             "Long release, so the drum rings out",
             {{"threshold", -30},
              {"hysteresis", 8},
              {"attack", 0.5},
              {"hold", 120},
              {"release", 450},
              {"range", -30},
              {"lookahead", "1 ms"},
              {"key_low_cut", 60},
              {"key_high_cut", 1000}}},
            {"Voice, less room",
             "Turns pauses down by 12 dB instead of cutting them",
             {{"threshold", -44},
              {"hysteresis", 6},
              {"attack", 2},
              {"hold", 200},
              {"release", 350},
              {"range", -12},
              {"key_low_cut", 120},
              {"key_high_cut", 8000}}},
            {"Guitar amp hiss",
             "Closes slowly behind the last ringing note",
             {{"threshold", -52}, {"hysteresis", 8}, {"attack", 1}, {"hold", 100}, {"release", 400}}},
            {"Follow the sidechain",
             "Plays only while another track does: bass locked to the kick",
             {{"threshold", -30}, {"attack", 1}, {"hold", 40}, {"release", 120}, {"source", "Sidechain"}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<GateProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<HistoryGraph>(static_cast<int>(kThreshold)); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::gate
