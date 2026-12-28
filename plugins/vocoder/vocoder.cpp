// SPDX-License-Identifier: MIT
// Vocoder: gives the vowels and rhythm of a voice to another sound. The other sound comes from notes, noise or the
// sidechain. Principle: H. Dudley, "Remaking Speech", J. Acoust. Soc. Am. 11, 1939.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/oscillator.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::vocoder {

namespace {

constexpr int kMaxBands = 32, kVoices = 8;
constexpr double kLowestBand = 100.0, kHighestBand = 9000.0;
enum Id : uint32_t { kSource = 1, kKey, kBands, kFormants, kAttack, kRelease, kConsonants, kDry, kWet };
enum Source { Notes, Noise, Sidechain };
constexpr int kBandCounts[] = {8, 12, 16, 24, 32};

double bandHz(int band, int count) {
    return kLowestBand * std::pow(kHighestBand / kLowestBand, static_cast<double>(band) / (count - 1));
}

// Two band-pass filters in a row for every band. All bands are worked on side by side.
class Bank {
public:
    void reset() { std::fill(&state_[0][0], &state_[0][0] + 4 * kMaxBands, 0.0f); }
    void tune(int count, double ratio, double sampleRate) {
        const double spacing = std::pow(kHighestBand / kLowestBand, 1.0 / (count - 1));
        // Neighbours meet at half of their level.
        const double q = 1.0 / (std::sqrt(spacing) - 1.0 / std::sqrt(spacing));
        for (int b = 0; b < kMaxBands; ++b) {
            const double hz = std::min(bandHz(std::min(b, count - 1), count) * ratio, 0.45 * sampleRate);
            const SvfCoefficients c = SvfCoefficients::make(FilterType::BandPass, hz, q, 0.0, sampleRate);
            a1_[b] = static_cast<float>(c.a1);
            a2_[b] = static_cast<float>(c.a2);
            a3_[b] = static_cast<float>(c.a3);
            gain_[b] = static_cast<float>(c.k);
        }
    }
    void process(float in, float* out) {
        for (int b = 0; b < kMaxBands; ++b) out[b] = in;
        for (int section = 0; section < 2; ++section) {
            float* s1 = state_[2 * section];
            float* s2 = state_[2 * section + 1];
            for (int b = 0; b < kMaxBands; ++b) {
                const float v3 = out[b] - s2[b];
                const float v1 = a1_[b] * s1[b] + a2_[b] * v3;
                const float v2 = s2[b] + a2_[b] * s1[b] + a3_[b] * v3;
                s1[b] = 2.0f * v1 - s1[b];
                s2[b] = 2.0f * v2 - s2[b];
                out[b] = gain_[b] * v1;
            }
        }
    }

private:
    float a1_[kMaxBands] = {}, a2_[kMaxBands] = {}, a3_[kMaxBands] = {}, gain_[kMaxBands] = {};
    float state_[4][kMaxBands] = {};
};

class VocoderProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        consonantFilter_ = SvfCoefficients::make(FilterType::HighPass, 5000.0, kButterworthQ, 0.0, sampleRate);
        follow_ = smoothingCoefficient(15.0, sampleRate);
        for (Smoothed* s : {&dry_, &wet_, &consonants_}) s->prepare(sampleRate);
        for (Voice& v : voices_) v.level.prepare(sampleRate, 5.0);
    }

    void reset() override {
        for (Bank* b : {&voiceBank_, &carrierBanks_[0], &carrierBanks_[1]}) b->reset();
        for (Svf& f : consonantFilters_) f.reset();
        std::fill(std::begin(voiceLevel_), std::end(voiceLevel_), 0.0f);
        for (auto& side : carrierLevel_) std::fill(std::begin(side), std::end(side), 0.0f);
        carrierTotal_[0] = carrierTotal_[1] = 0.0f;
        for (Voice& v : voices_) {
            v.key = -1;
            v.phase[0] = 0.0;
            v.phase[1] = 0.37;
            v.level.setTarget(0.0f);
            v.level.snap();
        }
        played_ = false;
        bend_ = 0.0f;
        clock_ = 0;
        tunedBands_ = 0;
        update();
        for (Smoothed* s : {&dry_, &wet_, &consonants_}) s->snap();
    }

    uint32_t tail() const override { return msToSamples(params_.get(kRelease) * 7.0, sampleRate_); }

    void noteOn(int key, float) override {
        if (!played_) release(-1);  // The note that played by itself.
        played_ = true;
        start(key);
    }
    void noteOff(int key) override {
        if (played_) release(key);
    }
    void pitchBend(float semitones) override { bend_ = semitones; }

    void process(const AudioBlock& block) override {
        update();
        const int source = params_.geti(kSource);
        const bool useSide = source == Sidechain && block.side[0] != nullptr;
        double steps[kVoices][2] = {};
        for (int v = 0; v < kVoices; ++v)
            for (int side = 0; side < 2; ++side) {
                // Six cents apart left and right, for width.
                const double note = voices_[v].key + static_cast<double>(bend_) + (side == 0 ? -0.03 : 0.03);
                steps[v][side] = std::min(0.45, 440.0 * std::exp2((note - 69.0) / 12.0) / sampleRate_);
            }

        float voice[kMaxBands], carrier[kMaxBands];
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float in[2] = {block.in[0][i], block.in[1][i]};
            float sound[2] = {};
            if (useSide) {
                sound[0] = block.side[0][i];
                sound[1] = block.side[1][i];
            } else if (source == Noise) {
                sound[0] = 0.3f * static_cast<float>(noise_.next());
                sound[1] = 0.3f * static_cast<float>(noise_.next());
            } else if (source == Notes) {
                for (int v = 0; v < kVoices; ++v) {
                    const float level = voices_[v].level.next();
                    if (level < 1e-4f) continue;
                    for (int side = 0; side < 2; ++side) {
                        double& phase = voices_[v].phase[side];
                        sound[side] += level * static_cast<float>(sawWave(phase, steps[v][side]));
                        phase += steps[v][side];
                        if (phase >= 1.0) phase -= 1.0;
                    }
                }
            }

            voiceBank_.process(0.5f * (in[0] + in[1]), voice);
            for (int b = 0; b < kMaxBands; ++b) {
                const float level = std::fabs(voice[b]);
                const float speed = level > voiceLevel_[b] ? attack_ : release_;
                voiceLevel_[b] += speed * (level - voiceLevel_[b]);
            }
            const float dry = dry_.next(), wet = wet_.next(), consonants = consonants_.next();
            for (int side = 0; side < 2; ++side) {
                carrierBanks_[side].process(sound[side], carrier);
                carrierTotal_[side] += follow_ * (std::fabs(sound[side]) - carrierTotal_[side]);
                // Dividing by the level of the carrier makes every band as loud as that of the voice, whatever plays.
                // Bands with next to nothing in them stay quiet.
                const float least = 0.02f * carrierTotal_[side] + 1e-6f;
                float* levels = carrierLevel_[side];
                float sum = 0.0f;
                for (int b = 0; b < kMaxBands; ++b) {
                    levels[b] += follow_ * (std::fabs(carrier[b]) - levels[b]);
                    carrier[b] *= weight_[b] * voiceLevel_[b] / (levels[b] + least);
                }
                for (int b = 0; b < kMaxBands; ++b) sum += carrier[b];
                const float sharp = consonantFilters_[side].process(consonantFilter_, in[side]);
                block.out[side][i] = dry * in[side] + wet * (sum + consonants * sharp);
            }
        }
        for (int b = 0; b < kMaxBands; ++b)
            telemetry_.setCurve(0, static_cast<size_t>(b), weight_[b] != 0.0f ? voiceLevel_[b] : 0.0f);
    }

private:
    struct Voice {
        int key = -1;
        uint32_t age = 0;
        bool held = false;
        double phase[2] = {};
        Smoothed level;
    };

    void start(int key) {
        Voice* chosen = &voices_[0];
        for (Voice& v : voices_) {
            if (v.key == key && v.held) return;
            if (chosen->held != v.held ? !v.held : v.age < chosen->age) chosen = &v;
        }
        chosen->key = key;
        chosen->held = true;
        chosen->age = ++clock_;
        chosen->level.setTarget(0.3f);
    }
    void release(int key) {
        for (Voice& v : voices_)
            if (v.held && (key < 0 || v.key == key)) {
                v.held = false;
                v.level.setTarget(0.0f);
            }
    }

    void update() {
        const int count = kBandCounts[params_.geti(kBands)];
        const double formants = params_.get(kFormants);
        if (count != tunedBands_ || formants != tunedFormants_) {
            voiceBank_.tune(count, 1.0, sampleRate_);
            for (Bank& b : carrierBanks_) b.tune(count, std::exp2(formants / 12.0), sampleRate_);
            // Neighbours meet in opposite phase, so every other band is turned around.
            for (int b = 0; b < kMaxBands; ++b) weight_[b] = b >= count ? 0.0f : (b & 1) != 0 ? -1.0f : 1.0f;
            tunedBands_ = count;
            tunedFormants_ = formants;
        }
        attack_ = smoothingCoefficient(params_.get(kAttack), sampleRate_);
        release_ = smoothingCoefficient(params_.get(kRelease), sampleRate_);
        dry_.setTarget(params_.gain(kDry));
        wet_.setTarget(params_.gain(kWet));
        consonants_.setTarget(params_.getf(kConsonants) * 0.01f);
        // Until the first note arrives, one note plays by itself.
        const int drone = params_.geti(kKey);
        if (!played_ && (drone != drone_ || clock_ == 0)) {
            release(-1);
            start(drone);
            drone_ = drone;
        }
    }

    double sampleRate_ = 48000.0, tunedFormants_ = 0.0;
    int tunedBands_ = 0, drone_ = -1;
    uint32_t clock_ = 0;
    bool played_ = false;
    float bend_ = 0.0f, attack_ = 1.0f, release_ = 1.0f, follow_ = 1.0f;
    Bank voiceBank_, carrierBanks_[2];
    float voiceLevel_[kMaxBands] = {}, carrierLevel_[2][kMaxBands] = {}, weight_[kMaxBands] = {};
    float carrierTotal_[2] = {};
    std::array<Voice, kVoices> voices_;
    NoiseSource noise_;
    SvfCoefficients consonantFilter_;
    Svf consonantFilters_[2];
    Smoothed dry_, wet_, consonants_;
};

// The level of the voice in every band.
class VocoderGraph final : public Graph {
public:
    float height() const override { return 110.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const DbScale scale{0.0f, -60.0f};
        scale.grid(canvas, area, 12.0f);
        const int count = kBandCounts[context.params.geti(kBands)];
        const Rect plot = {area.x + 6.0f, area.y, area.w - 34.0f, area.h - 14.0f};
        const float width = plot.w / static_cast<float>(count);
        int labelled = 0;
        for (int b = 0; b < count; ++b) {
            const float x = plot.x + width * static_cast<float>(b);
            const float y = std::min(scale.y(area, gainToDb(context.telemetry.curve(0, static_cast<size_t>(b))) + 6.0f),
                                     plot.bottom());
            canvas.fillRect({x + 1.0f, y, width - 2.0f, plot.bottom() - y}, theme::accent);
            constexpr int kMarks[] = {200, 500, 1000, 2000, 5000};
            if (labelled < 5 && bandHz(b, count) >= kMarks[labelled] * 0.95) {
                const std::string text = kMarks[labelled] < 1000 ? std::to_string(kMarks[labelled])
                                                                 : std::to_string(kMarks[labelled] / 1000) + "k";
                canvas.text(x + width * 0.5f, area.bottom() - 7.0f, text, 9.0f, theme::muted, Align::Center);
                ++labelled;
            }
        }
    }
    bool tick(GraphContext& context) override {
        float sum = 0.0f;
        for (size_t b = 0; b < kMaxBands; ++b) sum += context.telemetry.curve(0, b);
        const bool changed = std::fabs(sum - shown_) > 1e-4f;
        shown_ = sum;
        return changed;
    }

private:
    float shown_ = 0.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.vocoder";
        p.name = "Beleth Vocoder";
        p.description = "Makes any sound talk";
        p.notesIn = true;
        p.sidechain = true;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_FILTER};
        std::vector<std::string> counts;
        for (const int c : kBandCounts) counts.push_back(std::to_string(c));
        p.params = {
            choice(kSource, "source", "Plays", {"Notes", "Noise", "Sidechain"}, Notes),
            keyNumber(kKey, "key", "Without notes", 45),
            choice(kBands, "bands", "Bands", counts, 2),
            linear(kFormants, "formants", "Formants", -12.0, 12.0, 0.0, Unit::Semitones),
            milliseconds(kAttack, "attack", "Attack", 0.5, 50.0, 2.0),
            milliseconds(kRelease, "release", "Release", 5.0, 1000.0, 35.0),
            percent(kConsonants, "consonants", "Consonants", 0.0, 100.0, 35.0),
            level(kDry, "dry", "Dry", -60.0, 6.0, -60.0),
            level(kWet, "wet", "Wet", -60.0, 12.0, 0.0),
        };
        p.presets = {
            {"Robot",
             "One low note. Send notes to the track to play it",
             {{"bands", "16"}, {"key", "A2"}, {"wet", -1}}},
            {"Clear speech",
             "Many bands and fast followers, every word is understood",
             {{"bands", "32"}, {"release", 20}, {"consonants", 60}}},
            {"Vintage",
             "Ten or so wide bands, as in the first musical vocoders",
             {{"wet", -1}, {"bands", "12"}, {"attack", 5}, {"release", 60}, {"consonants", 20}}},
            {"Whisper",
             "Noise takes the place of the voice",
             {{"source", "Noise"}, {"bands", "24"}, {"release", 25}, {"consonants", 0}}},
            {"Talking synth",
             "The sidechain plays: route a pad or guitar to it",
             {{"source", "Sidechain"}, {"bands", "24"}}},
            {"Frozen vowels",
             "Slow release, so words melt into a pad",
             {{"bands", "24"}, {"attack", 20}, {"release", 700}, {"consonants", 0}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<VocoderProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<VocoderGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::vocoder
