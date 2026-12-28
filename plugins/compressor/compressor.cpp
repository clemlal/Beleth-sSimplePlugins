// SPDX-License-Identifier: MIT
// Single-band compressor.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/dynamics.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::compressor {

namespace {

enum Id : uint32_t {
    kThreshold = 1,
    kRatio,
    kKnee,
    kAttack,
    kRelease,
    kRms,
    kLookahead,
    kMakeup,
    kAutoMakeup,
    kMix,
    kSource,
    kLowCut,
    kHighCut,
    kListen
};
constexpr double kLookaheadMs[] = {0.0, 1.0, 2.0, 5.0, 10.0};

// Gives back half of what a full-scale signal would lose.
float makeupDb(const ParamStore& p) {
    const float automatic =
        p.on(kAutoMakeup) ? -0.5f * compressorGainDb(0.0f, p.getf(kThreshold), p.getf(kRatio), p.getf(kKnee)) : 0.0f;
    return p.getf(kMakeup) + automatic;
}

class CompressorProcessor final : public Processor {
public:
    using Processor::Processor;

    uint32_t latency(double sampleRate) const override {
        return msToSamples(kLookaheadMs[params_.geti(kLookahead)], sampleRate);
    }

    void prepare(double sampleRate, uint32_t) override {
        lookahead_.prepare(latency(sampleRate));
        filter_.prepare(sampleRate);
        detector_.prepare(sampleRate);
        smoother_.prepare(sampleRate);
        makeup_.prepare(sampleRate);
        mix_.prepare(sampleRate);
    }

    void reset() override {
        lookahead_.reset();
        filter_.reset();
        detector_.reset();
        smoother_.reset();
        update();
        makeup_.snap();
        mix_.snap();
    }

    void process(const AudioBlock& block) override {
        update();
        const float threshold = params_.getf(kThreshold), ratio = params_.getf(kRatio), knee = params_.getf(kKnee);
        const bool listen = params_.on(kListen);
        const bool external = params_.on(kSource) && block.side[0] != nullptr;
        float loudest = -120.0f, deepest = 0.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            float keyLeft = external ? block.side[0][i] : block.in[0][i];
            float keyRight = external ? block.side[1][i] : block.in[1][i];
            filter_.process(keyLeft, keyRight);
            const float levelDb = detector_.processDb(keyLeft, keyRight);
            const float gainDb = smoother_.process(compressorGainDb(levelDb, threshold, ratio, knee));

            float left = block.in[0][i], right = block.in[1][i];
            lookahead_.process(left, right);
            const float mix = mix_.next();
            const float gain = 1.0f + mix * (dbToGain(gainDb) * makeup_.next() - 1.0f);
            block.out[0][i] = listen ? keyLeft : left * gain;
            block.out[1][i] = listen ? keyRight : right * gain;
            loudest = std::max(loudest, levelDb);
            deepest = std::min(deepest, gainDb);
        }
        telemetry_.setMeter(0, loudest);
        telemetry_.setMeter(1, deepest);
    }

private:
    void update() {
        filter_.set(params_.get(kLowCut), params_.get(kHighCut));
        detector_.setWindow(params_.get(kRms));
        smoother_.set(params_.get(kAttack), params_.get(kRelease));
        makeup_.setTarget(dbToGain(makeupDb(params_)));
        mix_.setTarget(params_.getf(kMix) * 0.01f);
    }

    LookaheadDelay lookahead_;
    BandLimiter filter_;
    LevelDetector detector_;
    GainSmoother smoother_;
    Smoothed makeup_, mix_;
};

// The transfer curve on the left, the scrolling history on the right.
class CompressorGraph final : public Graph {
public:
    float height() const override { return 170.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const Rect curveArea = {area.x, area.y, area.h, area.h};
        history_.paint(canvas, {area.x + area.h + 10.0f, area.y, area.w - area.h - 10.0f, area.h}, context);
        canvas.fillRect({area.x + area.h, area.y, 10.0f, area.h}, theme::background);
        canvas.strokeRect(curveArea, theme::track, 1.0f);

        constexpr float kFloor = -60.0f, kTop = 6.0f;
        const auto at = [&](float inDb, float outDb) {
            const auto t = [&](float db) { return (std::clamp(db, kFloor, kTop) - kFloor) / (kTop - kFloor); };
            return Point{curveArea.x + t(inDb) * curveArea.w, curveArea.bottom() - t(outDb) * curveArea.h};
        };
        const float threshold = context.params.getf(kThreshold), ratio = context.params.getf(kRatio);
        const float knee = context.params.getf(kKnee);
        canvas.line(at(kFloor, kFloor), at(kTop, kTop), theme::track, 1.0f);
        std::vector<Point> curve;
        for (float db = kFloor; db <= kTop; db += 1.0f)
            curve.push_back(at(db, db + compressorGainDb(db, threshold, ratio, knee)));
        canvas.polyline(curve, theme::accent, 1.6f);
        const float levelDb = context.telemetry.meter(0);
        if (levelDb > kFloor) canvas.circle(at(levelDb, levelDb + context.telemetry.meter(1)), 3.5f, theme::text);
        canvas.text(curveArea.x + 8.0f, curveArea.y + 11.0f, "Out / in", 10.0f, theme::muted);
    }
    bool tick(GraphContext& context) override { return history_.tick(context); }

private:
    HistoryGraph history_{static_cast<int>(kThreshold)};
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.compressor";
        p.name = "Beleth Compressor";
        p.description = "Clean compressor with soft knee, lookahead and sidechain";
        p.sidechain = true;
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_COMPRESSOR};
        p.params = {
            decibels(kThreshold, "threshold", "Threshold", -60.0, 0.0, -18.0),
            logarithmic(kRatio, "ratio", "Ratio", 1.0, 100.0, 4.0, Unit::Ratio),
            decibels(kKnee, "knee", "Knee", 0.0, 24.0, 6.0),
            milliseconds(kAttack, "attack", "Attack", 0.05, 500.0, 5.0),
            milliseconds(kRelease, "release", "Release", 5.0, 5000.0, 120.0),
            milliseconds(kRms, "rms", "RMS window", 0.0, 200.0, 0.0),
            choice(kLookahead, "lookahead", "Lookahead", {"Off", "1 ms", "2 ms", "5 ms", "10 ms"}, 0),
            decibels(kMakeup, "makeup", "Output gain", -24.0, 24.0, 0.0),
            toggle(kAutoMakeup, "auto_makeup", "Auto makeup", false),
            percent(kMix, "mix", "Mix", 0.0, 100.0, 100.0),
            choice(kSource, "source", "Listen to", {"Track", "Sidechain"}, 0),
            hertz(kLowCut, "key_low_cut", "Key low cut", 20.0, 5000.0, 20.0),
            hertz(kHighCut, "key_high_cut", "Key high cut", 200.0, 20000.0, 20000.0),
            toggle(kListen, "listen", "Hear the key", false),
        };
        // Thresholds expect tracks that average about -18 dBFS. Slow attacks let transients through, fast ones catch
        // them. Attack plus RMS window stay longer than a cycle of the lowest note, or the compressor bends the wave.
        p.presets = {
            {"Voice, even level",
             "Slow and soft: 3 to 6 dB of reduction on normal words",
             {{"threshold", -21},
              {"ratio", 3},
              {"knee", 10},
              {"attack", 12},
              {"release", 150},
              {"rms", 10},
              {"auto_makeup", true}}},
            {"Voice, catch peaks",
             "Fast, only for loud words; put it before the even one",
             {{"threshold", -10}, {"ratio", 5}, {"knee", 4}, {"attack", 1}, {"release", 60}}},
            {"De-esser",
             "Listens above 5 kHz, turns down on S and T sounds",
             {{"threshold", -28},
              {"ratio", 4},
              {"knee", 6},
              {"attack", 0.5},
              {"release", 50},
              {"lookahead", "1 ms"},
              {"key_low_cut", 5000},
              {"key_high_cut", 11000}}},
            {"Drum punch",
             "The 30 ms attack leaves the hit alone and holds the ring",
             {{"threshold", -20}, {"ratio", 4}, {"knee", 3}, {"attack", 30}, {"release", 90}, {"makeup", 3}}},
            {"Parallel drums",
             "Crushed and blended in: denser without losing the hits",
             {{"threshold", -36},
              {"ratio", 10},
              {"knee", 6},
              {"attack", 1},
              {"release", 100},
              {"makeup", 14},
              {"mix", 35}}},
            {"Bass, steady",
             "Attack longer than one cycle of low E, so it stays clean",
             {{"threshold", -24},
              {"ratio", 4},
              {"knee", 6},
              {"attack", 30},
              {"release", 200},
              {"rms", 25},
              {"auto_makeup", true}}},
            {"Mix glue",
             "One or two dB on the whole mix; the bass does not pump it",
             {{"threshold", -18},
              {"ratio", 2},
              {"knee", 8},
              {"attack", 30},
              {"release", 250},
              {"rms", 10},
              {"key_low_cut", 100}}},
            {"Duck under the sidechain",
             "Makes room for a kick or a voice sent to the sidechain",
             {{"threshold", -20}, {"ratio", 3}, {"knee", 6}, {"attack", 3}, {"release", 180}, {"source", "Sidechain"}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<CompressorProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<CompressorGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::compressor
