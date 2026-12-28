// SPDX-License-Identifier: MIT
// Small polyphonic synthesiser: four mixed waves and an envelope.
// Band-limiting: V. Valimaki and A. Huovilainen, "Antialiasing Oscillators in Subtractive Synthesis", IEEE SPM, 2007.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::synth {

namespace {

constexpr int kVoices = 32;
enum Id : uint32_t {
    kSine = 1,
    kTriangle,
    kSaw,
    kSquare,
    kPulseWidth,
    kOctave,
    kTune,
    kGlide,
    kAttack,
    kDecay,
    kSustain,
    kRelease,
    kVolume
};

// Correction that rounds off a waveform step, spread over the two samples around it.
double polyBlep(double phase, double step) {
    if (phase < step) {
        const double t = phase / step;
        return t + t - t * t - 1.0;
    }
    if (phase > 1.0 - step) {
        const double t = (phase - 1.0) / step;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

struct Voice {
    enum class Stage { Off, Attack, Decay, Release };
    Stage stage = Stage::Off;
    int key = -1;
    uint64_t age = 0;
    float velocity = 0.0f, envelope = 0.0f;
    double phase = 0.0, note = 0.0;
};

class SynthProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        volume_.prepare(sampleRate);
        for (PeakMeter& m : meters_) m.prepare(sampleRate);
    }

    void reset() override {
        for (Voice& v : voices_) v = Voice();
        lastNote_ = -1.0;
        bend_ = 0.0f;
        volume_.setTarget(params_.gain(kVolume));
        volume_.snap();
    }

    uint32_t tail() const override { return static_cast<uint32_t>(params_.get(kRelease) * 0.001 * sampleRate_); }

    void noteOn(int key, float velocity) override {
        Voice* chosen = nullptr;
        for (Voice& v : voices_)
            if (v.stage != Voice::Stage::Off && v.key == key) chosen = &v;
        for (Voice& v : voices_)
            if (chosen == nullptr && v.stage == Voice::Stage::Off) chosen = &v;
        if (chosen == nullptr) {
            // Steal the oldest voice, preferring one that is already fading out.
            chosen = &voices_[0];
            for (Voice& v : voices_) {
                const bool vFading = v.stage == Voice::Stage::Release,
                           bestFading = chosen->stage == Voice::Stage::Release;
                if (vFading != bestFading ? vFading : v.age < chosen->age) chosen = &v;
            }
        }
        // A reused voice keeps its envelope and phase, so retriggering does not click.
        if (chosen->stage == Voice::Stage::Off) {
            chosen->envelope = 0.0f;
            chosen->phase = 0.0;
        }
        chosen->stage = Voice::Stage::Attack;
        chosen->key = key;
        chosen->age = ++clock_;
        chosen->velocity = velocity;
        chosen->note = params_.get(kGlide) > 0.0 && lastNote_ >= 0.0 ? lastNote_ : key;
        lastNote_ = key;
    }

    void noteOff(int key) override {
        for (Voice& v : voices_)
            if (v.stage != Voice::Stage::Off && (key < 0 || v.key == key)) v.stage = Voice::Stage::Release;
    }

    void pitchBend(float semitones) override { bend_ = semitones; }

    void process(const AudioBlock& block) override {
        std::fill_n(block.out[0], block.frames, 0.0f);
        const float sine = params_.gain(kSine), triangle = params_.gain(kTriangle);
        const float saw = params_.gain(kSaw), square = params_.gain(kSquare);
        const double width = params_.get(kPulseWidth) * 0.01;
        const double tuning = 12.0 * params_.get(kOctave) + 0.01 * params_.get(kTune) + static_cast<double>(bend_);
        const float attack = static_cast<float>(1.0 / std::max(1.0, params_.get(kAttack) * 0.001 * sampleRate_));
        // Exponential stages reach about 1% in the time shown.
        const float decay = smoothingCoefficient(params_.get(kDecay) / 4.6, sampleRate_);
        const float release = smoothingCoefficient(params_.get(kRelease) / 4.6, sampleRate_);
        const float sustain = params_.gain(kSustain);
        const double glide = 1.0 - std::exp(-static_cast<double>(block.frames) /
                                            std::max(1e-3, params_.get(kGlide) * 0.001 / 4.6 * sampleRate_));

        for (Voice& v : voices_) {
            if (v.stage == Voice::Stage::Off) continue;
            v.note += glide * (v.key - v.note);
            const double step = std::min(0.45, 440.0 * std::exp2((v.note + tuning - 69.0) / 12.0) / sampleRate_);
            const float loudness = v.velocity * v.velocity * 0.25f;
            for (uint32_t i = 0; i < block.frames; ++i) {
                switch (v.stage) {
                    case Voice::Stage::Attack:
                        v.envelope += attack;
                        if (v.envelope >= 1.0f) {
                            v.envelope = 1.0f;
                            v.stage = Voice::Stage::Decay;
                        }
                        break;
                    case Voice::Stage::Decay: v.envelope += decay * (sustain - v.envelope); break;
                    case Voice::Stage::Release:
                        v.envelope -= release * v.envelope;
                        if (v.envelope < 1e-4f) v.stage = Voice::Stage::Off;
                        break;
                    case Voice::Stage::Off: break;
                }
                if (v.stage == Voice::Stage::Off) break;

                // All four waves start rising from zero phase, so mixing them adds up instead of cancelling.
                double sample = 0.0;
                if (sine > 0.0f) sample += static_cast<double>(sine) * std::sin(2.0 * kPi * v.phase);
                if (triangle > 0.0f)
                    sample +=
                        static_cast<double>(triangle) * (1.0 - 4.0 * std::fabs(std::fmod(v.phase + 0.25, 1.0) - 0.5));
                if (saw > 0.0f) sample += static_cast<double>(saw) * (1.0 - 2.0 * v.phase + polyBlep(v.phase, step));
                if (square > 0.0f) {
                    double p = v.phase - width;
                    if (p < 0.0) p += 1.0;
                    const double wave = (v.phase < width ? 1.0 : -1.0) + polyBlep(v.phase, step) - polyBlep(p, step);
                    sample += static_cast<double>(square) * (wave - (2.0 * width - 1.0));  // Without its DC offset.
                }
                block.out[0][i] += static_cast<float>(sample) * v.envelope * loudness;
                v.phase += step;
                if (v.phase >= 1.0) v.phase -= 1.0;
            }
        }
        volume_.setTarget(params_.gain(kVolume));
        for (uint32_t i = 0; i < block.frames; ++i) block.out[1][i] = block.out[0][i] *= volume_.next();
        telemetry_.setMeter(0, meters_[0].process(block.out[0], block.frames));
        telemetry_.setMeter(1, meters_[1].process(block.out[1], block.frames));
    }

private:
    double sampleRate_ = 48000.0, lastNote_ = -1.0;
    uint64_t clock_ = 0;
    float bend_ = 0.0f;
    std::array<Voice, kVoices> voices_;
    Smoothed volume_;
    PeakMeter meters_[2];
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.synth";
        p.name = "Beleth Synth";
        p.description = "Small polyphonic synthesiser";
        p.instrument = true;
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER};
        p.params = {
            level(kSine, "sine", "Sine", -60.0, 0.0, 0.0),
            level(kTriangle, "triangle", "Triangle", -60.0, 0.0, -60.0),
            level(kSaw, "saw", "Saw", -60.0, 0.0, -60.0),
            level(kSquare, "square", "Square", -60.0, 0.0, -60.0),
            percent(kPulseWidth, "pulse_width", "Pulse width", 5.0, 95.0, 50.0),
            linear(kOctave, "octave", "Octave", -3.0, 3.0, 0.0, Unit::None),
            linear(kTune, "tune", "Fine tune", -100.0, 100.0, 0.0, Unit::Cents),
            milliseconds(kGlide, "glide", "Glide", 0.0, 1000.0, 0.0),
            milliseconds(kAttack, "attack", "Attack", 0.5, 5000.0, 3.0),
            milliseconds(kDecay, "decay", "Decay", 1.0, 10000.0, 400.0),
            level(kSustain, "sustain", "Sustain", -60.0, 0.0, -6.0),
            milliseconds(kRelease, "release", "Release", 1.0, 10000.0, 150.0),
            level(kVolume, "volume", "Volume", -60.0, 12.0, 0.0),
        };
        p.params[5].scale = Scale::Stepped;
        p.presets = {
            {"Sub bass",
             "A sine one octave down, to put under another bass",
             {{"octave", -1}, {"attack", 5}, {"sustain", 0}, {"release", 60}}},
            {"Square bass",
             "Odd harmonics, so it is heard on small speakers too",
             {{"square", -6},
              {"octave", -1},
              {"attack", 1},
              {"decay", 350},
              {"sustain", -10},
              {"release", 60},
              {"volume", -3}}},
            {"Pluck",
             "No sustain: the decay is the whole sound",
             {{"triangle", 0},
              {"sine", -60},
              {"square", -18},
              {"attack", 0.5},
              {"decay", 450},
              {"sustain", -60},
              {"release", 250}}},
            {"Soft pad",
             "Slow in and slow out, for held chords",
             {{"triangle", -3},
              {"sine", -6},
              {"saw", -20},
              {"attack", 700},
              {"decay", 2000},
              {"sustain", -3},
              {"release", 1500},
              {"volume", -4}}},
            {"Saw lead",
             "Every harmonic, with a short glide between notes",
             {{"sine", -60},
              {"saw", 0},
              {"square", -12},
              {"glide", 45},
              {"attack", 3},
              {"sustain", -2},
              {"release", 120},
              {"volume", -5}}},
            {"Game console",
             "The 25 % pulse wave of early sound chips",
             {{"sine", -60},
              {"square", 0},
              {"pulse_width", 25},
              {"attack", 0.5},
              {"decay", 200},
              {"sustain", -8},
              {"release", 30},
              {"volume", -6}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<SynthProcessor>(s, t); };
        p.createGraph = [] {
            return std::make_unique<LevelGraph>(std::vector<std::pair<std::string, size_t>>{{"Left", 0}, {"Right", 1}});
        };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::synth
