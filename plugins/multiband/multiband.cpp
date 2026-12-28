// SPDX-License-Identifier: MIT
// Four-band compressor.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/dynamics.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::multiband {

namespace {

constexpr uint32_t kBands = 4;
enum Id : uint32_t { kLowMid = 1, kMid, kHighMid, kKnee, kOutput };
enum BandId : uint32_t { kCompress, kThreshold, kRatio, kAttack, kRelease, kGain, kSolo, kMute };
constexpr uint32_t bandParam(uint32_t band, BandId id) { return 100 * (band + 1) + id; }

// Crossovers may be dragged past each other; the audio always uses them in order.
std::array<double, 3> crossovers(const ParamStore& params) {
    std::array<double, 3> f = {params.get(kLowMid), params.get(kMid), params.get(kHighMid)};
    std::sort(f.begin(), f.end());
    return f;
}

bool isAudible(const ParamStore& params, uint32_t band) {
    bool anySolo = false;
    for (uint32_t b = 0; b < kBands; ++b) anySolo = anySolo || params.on(bandParam(b, kSolo));
    return !params.on(bandParam(band, kMute)) && (!anySolo || params.on(bandParam(band, kSolo)));
}

// Fourth-order Linkwitz-Riley crossover: two Butterworth filters in a row on each side.
class Crossover {
public:
    void set(double hz, double sampleRate) {
        if (hz == hz_) return;
        hz_ = hz;
        low_ = SvfCoefficients::make(FilterType::LowPass, hz, kButterworthQ, 0, sampleRate);
        high_ = SvfCoefficients::make(FilterType::HighPass, hz, kButterworthQ, 0, sampleRate);
        all_ = SvfCoefficients::make(FilterType::AllPass, hz, kButterworthQ, 0, sampleRate);
    }
    void prepare() {
        hz_ = -1.0;
        reset();
    }
    void reset() {
        for (Svf& f : filters_) f.reset();
    }
    void split(int channel, float x, float& low, float& high) {
        Svf* f = &filters_[static_cast<size_t>(channel) * 5];
        low = f[1].process(low_, f[0].process(low_, x));
        high = f[3].process(high_, f[2].process(high_, x));
    }
    // The phase shift of this crossover without the split, for bands that did not go through it.
    float align(int channel, float x) { return filters_[static_cast<size_t>(channel) * 5 + 4].process(all_, x); }

private:
    double hz_ = -1.0;
    SvfCoefficients low_, high_, all_;
    std::array<Svf, 10> filters_;
};

class MultibandProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        for (Crossover& c : crossovers_) c.prepare();
        for (uint32_t b = 0; b < kBands; ++b) {
            smoothers_[b].prepare(sampleRate);
            gains_[b].prepare(sampleRate);
        }
        output_.prepare(sampleRate);
    }

    void reset() override {
        for (Crossover& c : crossovers_) c.reset();
        update();
        for (uint32_t b = 0; b < kBands; ++b) {
            smoothers_[b].reset();
            gains_[b].snap();
        }
        output_.snap();
    }

    void process(const AudioBlock& block) override {
        update();
        const float knee = params_.getf(kKnee);
        float thresholds[kBands], ratios[kBands], deepest[kBands] = {}, loudest[kBands];
        for (uint32_t b = 0; b < kBands; ++b) {
            thresholds[b] = params_.getf(bandParam(b, kThreshold));
            ratios[b] = params_.on(bandParam(b, kCompress)) ? params_.getf(bandParam(b, kRatio)) : 1.0f;
            loudest[b] = -120.0f;
        }
        for (uint32_t i = 0; i < block.frames; ++i) {
            float bands[2][kBands];
            for (int c = 0; c < 2; ++c) {
                float low = 0.0f, high = 0.0f;
                crossovers_[1].split(c, block.in[c][i], low, high);
                low = crossovers_[2].align(c, low);
                high = crossovers_[0].align(c, high);
                crossovers_[0].split(c, low, bands[c][0], bands[c][1]);
                crossovers_[2].split(c, high, bands[c][2], bands[c][3]);
            }
            float left = 0.0f, right = 0.0f;
            for (uint32_t b = 0; b < kBands; ++b) {
                const float levelDb = gainToDb(std::max(std::fabs(bands[0][b]), std::fabs(bands[1][b])));
                const float gainDb = smoothers_[b].process(compressorGainDb(levelDb, thresholds[b], ratios[b], knee));
                const float gain = dbToGain(gainDb) * gains_[b].next();
                left += bands[0][b] * gain;
                right += bands[1][b] * gain;
                deepest[b] = std::min(deepest[b], gainDb);
                loudest[b] = std::max(loudest[b], levelDb);
            }
            const float output = output_.next();
            block.out[0][i] = left * output;
            block.out[1][i] = right * output;
        }
        for (uint32_t b = 0; b < kBands; ++b) {
            telemetry_.setMeter(b, deepest[b]);
            telemetry_.setMeter(kBands + b, loudest[b]);
        }
    }

private:
    void update() {
        const auto f = crossovers(params_);
        for (size_t i = 0; i < f.size(); ++i) crossovers_[i].set(f[i], sampleRate_);
        for (uint32_t b = 0; b < kBands; ++b) {
            smoothers_[b].set(params_.get(bandParam(b, kAttack)), params_.get(bandParam(b, kRelease)));
            gains_[b].setTarget(isAudible(params_, b) ? params_.gain(bandParam(b, kGain)) : 0.0f);
        }
        output_.setTarget(params_.gain(kOutput));
    }

    double sampleRate_ = 48000.0;
    std::array<Crossover, 3> crossovers_;
    GainSmoother smoothers_[kBands];
    Smoothed gains_[kBands], output_;
};

// Bands side by side: level from below, gain reduction from the zero line, threshold dashed.
class MultibandGraph final : public Graph {
public:
    float height() const override { return 170.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const DbScale scale;
        const auto f = crossovers(context.params);
        for (uint32_t b = 0; b < kBands; ++b) {
            const float x0 = b == 0 ? area.x : FrequencyScale::x(area, f[b - 1]);
            const float x1 = b == kBands - 1 ? area.right() : FrequencyScale::x(area, f[b]);
            const Rect column = {x0 + 1.0f, area.y, std::max(0.0f, x1 - x0 - 2.0f), area.h};
            if (static_cast<int>(b) == context.page) canvas.fillRect(column, theme::grid);
            const bool audible = isAudible(context.params, b);
            const float levelY = scale.y(area, shown_[kBands + b]);
            canvas.fillRect({column.x, levelY, column.w, area.bottom() - levelY},
                            theme::level.withAlpha(audible ? 0.35f : 0.1f));
            const float zero = scale.y(area, 0.0f), reduced = scale.y(area, shown_[b]);
            canvas.fillRect({column.x, zero, column.w, std::max(1.5f, reduced - zero)},
                            theme::accent.withAlpha(audible ? 1.0f : 0.3f));
            const float threshold = scale.y(area, context.params.getf(bandParam(b, kThreshold)));
            for (float x = column.x; x < column.right() - 4.0f; x += 8.0f)
                canvas.fillRect({x, threshold - 0.5f, 4.0f, 1.0f}, theme::warning);
        }
        FrequencyScale::grid(canvas, area);
        scale.grid(canvas, area, 12.0f);
        for (const double hz : f)
            canvas.fillRect({FrequencyScale::x(area, hz) - 1.0f, area.y, 2.0f, area.h}, theme::muted);
    }

    void pointerDown(const Pointer& pointer, Rect area, GraphContext& context) override {
        dragging_ = 0;
        for (const uint32_t id : {kLowMid, kMid, kHighMid})
            if (std::fabs(FrequencyScale::x(area, context.params.get(id)) - pointer.position.x) < 6.0f) dragging_ = id;
        if (dragging_ != 0) {
            context.edits.beginEdit(dragging_);
            return;
        }
        const auto f = crossovers(context.params);
        const double hz = FrequencyScale::hz(area, pointer.position.x);
        context.page = static_cast<int>(std::count_if(f.begin(), f.end(), [hz](double edge) { return edge < hz; }));
    }
    void pointerDrag(const Pointer& pointer, Rect area, GraphContext& context) override {
        if (dragging_ != 0) context.edits.changeParam(dragging_, FrequencyScale::hz(area, pointer.position.x));
    }
    void pointerUp(GraphContext& context) override {
        if (dragging_ != 0) context.edits.endEdit(dragging_);
        dragging_ = 0;
    }

    bool tick(GraphContext& context) override {
        bool moving = false;
        for (uint32_t i = 0; i < 2 * kBands; ++i) {
            const float value = std::max(-60.0f, context.telemetry.meter(i));
            moving = moving || std::fabs(value - shown_[i]) > 0.05f;
            shown_[i] = value;
        }
        return moving;
    }

private:
    std::array<float, 2 * kBands> shown_ = {0, 0, 0, 0, -60, -60, -60, -60};
    uint32_t dragging_ = 0;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.multiband";
        p.name = "Beleth Multiband";
        p.description = "Four-band compressor with phase-aligned crossovers";
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_COMPRESSOR, CLAP_PLUGIN_FEATURE_MASTERING};
        const char* names[kBands] = {"Low", "Low mid", "High mid", "High"};
        const char* keys[kBands] = {"low_", "lowmid_", "highmid_", "high_"};
        const double attacks[kBands] = {20.0, 10.0, 5.0, 2.0}, releases[kBands] = {200.0, 150.0, 100.0, 80.0};
        for (uint32_t b = 0; b < kBands; ++b) {
            const auto id = [b](BandId i) { return bandParam(b, i); };
            for (ParamInfo param : {
                     toggle(id(kCompress), "compress", "Compress", true),
                     decibels(id(kThreshold), "threshold", "Threshold", -60.0, 0.0, -20.0),
                     logarithmic(id(kRatio), "ratio", "Ratio", 1.0, 100.0, 2.0, Unit::Ratio),
                     milliseconds(id(kAttack), "attack", "Attack", 0.05, 500.0, attacks[b]),
                     milliseconds(id(kRelease), "release", "Release", 5.0, 5000.0, releases[b]),
                     decibels(id(kGain), "gain", "Gain", -24.0, 24.0, 0.0),
                     toggle(id(kSolo), "solo", "Solo", false),
                     toggle(id(kMute), "mute", "Mute", false),
                 }) {
                param.key = keys[b] + param.key;
                p.params.push_back(onPage(names[b], param));
            }
        }
        p.params.push_back(hertz(kLowMid, "crossover_1", "Crossover 1", 20.0, 20000.0, 120.0));
        p.params.push_back(hertz(kMid, "crossover_2", "Crossover 2", 20.0, 20000.0, 1000.0));
        p.params.push_back(hertz(kHighMid, "crossover_3", "Crossover 3", 20.0, 20000.0, 5000.0));
        p.params.push_back(decibels(kKnee, "knee", "Knee", 0.0, 24.0, 6.0));
        p.params.push_back(decibels(kOutput, "output", "Output gain", -24.0, 24.0, 0.0));
        // Bands that a preset does not need are switched off, so they pass through untouched.
        const auto only = [names = std::vector<std::string>{"low_", "lowmid_", "highmid_", "high_"}](
                              const std::string& used, std::vector<Setting> settings) {
            for (const std::string& name : names)
                if (name != used) settings.push_back({name + "compress", false});
            return settings;
        };
        p.presets = {
            {"Master glue",
             "Low ratios everywhere: one or two dB in each band",
             {{"low_threshold", -16},
              {"low_ratio", 2},
              {"low_attack", 40},
              {"low_release", 250},
              {"lowmid_threshold", -18},
              {"lowmid_ratio", 1.6},
              {"lowmid_attack", 25},
              {"lowmid_release", 180},
              {"highmid_threshold", -22},
              {"highmid_ratio", 1.6},
              {"highmid_attack", 15},
              {"highmid_release", 120},
              {"high_threshold", -28},
              {"high_ratio", 1.6},
              {"high_attack", 8},
              {"high_release", 90},
              {"knee", 10}}},
            {"De-esser", "Only turns down what lies above 5.5 kHz",
             only("high_", {{"high_threshold", -30},
                            {"high_ratio", 4},
                            {"high_attack", 0.5},
                            {"high_release", 50},
                            {"crossover_3", 5500}})},
            {"Tight bass", "Evens out boomy notes below 150 Hz, nothing else",
             only("low_", {{"low_threshold", -26},
                           {"low_ratio", 4},
                           {"low_attack", 30},
                           {"low_release", 200},
                           {"crossover_1", 150}})},
            {"Less harsh", "Holds back 2 to 5 kHz, where ears are most sensitive",
             only("highmid_", {{"highmid_threshold", -32},
                               {"highmid_ratio", 3},
                               {"highmid_attack", 4},
                               {"highmid_release", 80},
                               {"crossover_2", 2000},
                               {"crossover_3", 5000}})},
            {"Speech",
             "Steady voice for podcasts and video",
             {{"low_threshold", -22},
              {"low_ratio", 3},
              {"lowmid_threshold", -22},
              {"lowmid_ratio", 3},
              {"highmid_threshold", -26},
              {"highmid_ratio", 3},
              {"high_threshold", -32},
              {"high_ratio", 4},
              {"high_attack", 1},
              {"high_release", 60},
              {"crossover_1", 150},
              {"crossover_2", 900},
              {"crossover_3", 5000},
              {"output", 4}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<MultibandProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<MultibandGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::multiband
