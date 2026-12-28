// SPDX-License-Identifier: MIT
// Drum kit made from oscillators and noise, on the usual General MIDI keys. Good reading on how the classic circuits
// work, which shaped the recipes below:
// K. Werner, J. Abel and J. Smith, "A Physically-Informed, Circuit-Bendable, Digital Model of the Roland TR-808 Bass
// Drum Circuit", DAFx 2014, and "The TR-808 Cymbal", ICMC 2014. The second tone of the drum skins follows the modes of
// an ideal round membrane: N. Fletcher and T. Rossing, "The Physics of Musical Instruments", chapter 3.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/oscillator.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::drums {

namespace {

enum Id : uint32_t {
    kKickPitch = 1,
    kKickSweep,
    kKickSweepTime,
    kKickDecay,
    kKickClick,
    kKickDrive,
    kKickLevel,
    kSnarePitch,
    kSnareDecay,
    kSnareMix,
    kSnareColour,
    kSnareNoiseDecay,
    kSnareLevel,
    kSnarePan,
    kClapColour,
    kClapSpread,
    kClapDecay,
    kClapLevel,
    kClapPan,
    kHatPitch,
    kHatColour,
    kHatMetal,
    kHatClosed,
    kHatOpen,
    kHatLevel,
    kHatPan,
    kTomPitch,
    kTomRange,
    kTomSweep,
    kTomDecay,
    kTomLevel,
    kTomSpread,
    kCymbalPitch,
    kCymbalColour,
    kCymbalMetal,
    kCymbalDecay,
    kCymbalLevel,
    kCymbalPan,
    kVelocity,
    kVolume
};

enum class Drum { Kick, Snare, Clap, ClosedHat, OpenHat, Tom, Cymbal, None };

// What a key plays. Toms are numbered from low to high.
struct Hit {
    Drum drum = Drum::None;
    int tom = 0;
};
constexpr int kTomKeys[] = {41, 43, 45, 47, 48, 50};
Hit hitFor(int key) {
    switch (key) {
        case 35:
        case 36: return {Drum::Kick};
        case 38:
        case 40: return {Drum::Snare};
        case 39: return {Drum::Clap};
        case 42:
        case 44: return {Drum::ClosedHat};
        case 46: return {Drum::OpenHat};
        case 49:
        case 51:
        case 52:
        case 55:
        case 57:
        case 59: return {Drum::Cymbal};
        default: break;
    }
    for (int t = 0; t < 6; ++t)
        if (kTomKeys[t] == key) return {Drum::Tom, t};
    return {};
}

struct Pad {
    const char* name;
    int key, page;
};
constexpr Pad kPads[] = {{"Kick", 36, 0},  {"Snare", 38, 1}, {"Clap", 39, 2},  {"Closed", 42, 3}, {"Open", 46, 3},
                         {"Tom 1", 41, 4}, {"Tom 2", 45, 4}, {"Tom 3", 50, 4}, {"Crash", 49, 5}};
constexpr size_t kPadCount = std::size(kPads);

// Square waves without simple ratios between them sound like metal.
constexpr double kMetal[] = {211.0, 270.3, 321.4, 379.2, 451.1, 512.9};
// The second mode of a round membrane, relative to the first.
constexpr double kSecondMode = 1.593;

struct Voice {
    Hit hit;
    int key = 0;
    uint64_t age = 0, time = 0;
    float gain = 0.0f;
    // Makes room for the next hit of the same drum.
    float fade = 1.0f, fadeStep = 0.0f;
    double phase[6] = {};
    double body = 1.0, second = 1.0, noise = 1.0, sweep = 1.0, click = 1.0;
    Svf filters[4];
    NoiseSource random;
};

class DrumsProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        volume_.prepare(sampleRate);
    }

    void reset() override {
        for (Voice& v : voices_) v = Voice();
        volume_.setTarget(params_.gain(kVolume));
        volume_.snap();
        for (size_t p = 0; p < kPadCount; ++p) telemetry_.setMeter(p, 0.0f);
    }

    uint32_t tail() const override {
        double longest = 0.0;
        for (const Id id : {kKickDecay, kSnareDecay, kSnareNoiseDecay, kClapDecay, kHatOpen, kTomDecay, kCymbalDecay})
            longest = std::max(longest, params_.get(id));
        return msToSamples(2.0 * longest, sampleRate_);
    }

    void noteOn(int key, float velocity) override {
        const Hit hit = hitFor(key);
        if (hit.drum == Drum::None) return;
        const auto isHat = [](Drum d) { return d == Drum::ClosedHat || d == Drum::OpenHat; };
        for (Voice& v : voices_)
            // The two hats are one instrument: closing it stops the open sound.
            if ((v.hit.drum == hit.drum && v.hit.tom == hit.tom) || (isHat(v.hit.drum) && isHat(hit.drum)))
                stop(v, 5.0);
        Voice* chosen = &voices_[0];
        for (Voice& v : voices_) {
            if (v.hit.drum == Drum::None) {
                chosen = &v;
                break;
            }
            if (v.age < chosen->age) chosen = &v;
        }
        *chosen = Voice();
        chosen->hit = hit;
        chosen->key = key;
        chosen->age = ++clock_;
        const float amount = params_.getf(kVelocity) * 0.01f;
        chosen->gain = 1.0f + amount * (velocity * velocity - 1.0f);
        chosen->random = NoiseSource(static_cast<uint32_t>(clock_) * 2654435769u | 1u);
        // Six waves that all start together would click.
        for (double& phase : chosen->phase)
            phase = hit.drum == Drum::Kick || hit.drum == Drum::Snare || hit.drum == Drum::Tom
                        ? 0.0
                        : 0.5 + 0.5 * chosen->random.next();
    }

    void noteOff(int key) override {
        if (key >= 0) return;  // Drums ring out by themselves.
        for (Voice& v : voices_) stop(v, 60.0);
    }

    void process(const AudioBlock& block) override {
        for (const Pad& pad : kPads)
            if (telemetry_.takePressed(pad.key)) noteOn(pad.key, 0.8f);
        std::fill_n(block.out[0], block.frames, 0.0f);
        std::fill_n(block.out[1], block.frames, 0.0f);
        float levels[kPadCount] = {};
        for (Voice& v : voices_) {
            float peak = 0.0f;
            switch (v.hit.drum) {
                case Drum::Kick: peak = kick(v, block); break;
                case Drum::Snare: peak = snare(v, block); break;
                case Drum::Clap: peak = clap(v, block); break;
                case Drum::ClosedHat:
                case Drum::OpenHat: peak = hat(v, block); break;
                case Drum::Tom: peak = tom(v, block); break;
                case Drum::Cymbal: peak = cymbal(v, block); break;
                case Drum::None: continue;
            }
            for (size_t p = 0; p < kPadCount; ++p) {
                const Hit pad = hitFor(kPads[p].key);
                if (pad.drum == v.hit.drum && pad.tom / 2 == v.hit.tom / 2) levels[p] = std::max(levels[p], peak);
            }
        }
        for (size_t p = 0; p < kPadCount; ++p) telemetry_.setMeter(p, levels[p]);
        volume_.setTarget(params_.gain(kVolume));
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float volume = volume_.next();
            block.out[0][i] *= volume;
            block.out[1][i] *= volume;
        }
    }

private:
    void stop(Voice& v, double ms) {
        if (v.hit.drum != Drum::None && v.fadeStep == 0.0f)
            v.fadeStep = static_cast<float>(1000.0 / (ms * sampleRate_));
    }

    // Factor per sample that brings an envelope to 1 % in this time.
    double falling(double ms) const { return std::exp(-4.6 / (ms * 0.001 * sampleRate_)); }

    SvfCoefficients filter(FilterType type, double hz, double q) const {
        return SvfCoefficients::make(type, hz, q, 0.0, sampleRate_);
    }

    void advance(double& phase, double hz) const {
        phase += std::min(0.45, hz / sampleRate_);
        if (phase >= 1.0) phase -= 1.0;
    }

    // Adds a voice to the output and returns how loud it was. `next` makes one sample, `rest` says what is left of it.
    template <typename Next, typename Rest>
    float render(Voice& v, const AudioBlock& block, float level, float pan, Next next, Rest rest) const {
        const float left = level * v.gain * std::min(1.0f, 1.0f - pan);
        const float right = level * v.gain * std::min(1.0f, 1.0f + pan);
        float peak = 0.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float sample = static_cast<float>(next()) * v.fade;
            ++v.time;
            peak = std::max(peak, std::fabs(sample));
            block.out[0][i] += left * sample;
            block.out[1][i] += right * sample;
            v.fade -= v.fadeStep;
            if (v.fade <= 0.0f || rest() < 1e-4) {
                v.hit = {};
                break;
            }
        }
        return peak * v.gain;
    }

    // A sine that falls in pitch, as if the skin were tightest when it is hit, and a short tick for the beater.
    float kick(Voice& v, const AudioBlock& block) {
        const double pitch = params_.get(kKickPitch), sweep = params_.get(kKickSweep) / 12.0;
        const double sweepFall = falling(params_.get(kKickSweepTime)), fall = falling(params_.get(kKickDecay));
        const double clickFall = falling(8.0), click = params_.get(kKickClick) * 0.012;
        const double drive = params_.get(kKickDrive) * 0.05, makeup = drive > 0.0 ? 1.0 / std::tanh(drive) : 1.0;
        const SvfCoefficients tick = filter(FilterType::BandPass, 3000.0, 0.6);
        return render(
            v, block, params_.gain(kKickLevel) * 0.7f, 0.0f,
            [&] {
                advance(v.phase[0], pitch * std::exp2(sweep * v.sweep));
                double x = std::sin(2.0 * kPi * v.phase[0]) * v.body;
                if (drive > 0.0) x = std::tanh(drive * x) * makeup;
                x += click * v.click *
                     static_cast<double>(v.filters[0].process(tick, static_cast<float>(v.random.next())));
                v.body *= fall;
                v.sweep *= sweepFall;
                v.click *= clickFall;
                return x;
            },
            [&] { return v.body; });
    }

    // Two tones of the skin, and the wires underneath as noise with its own length.
    float snare(Voice& v, const AudioBlock& block) {
        const double pitch = params_.get(kSnarePitch), fall = falling(params_.get(kSnareDecay));
        const double secondFall = falling(params_.get(kSnareDecay) * 0.6), sweepFall = falling(25.0);
        const double noiseFall = falling(params_.get(kSnareNoiseDecay));
        const double mix = params_.get(kSnareMix) * 0.01, colour = params_.get(kSnareColour);
        const SvfCoefficients wide = filter(FilterType::BandPass, colour, 0.5);
        const SvfCoefficients low = filter(FilterType::HighPass, 0.25 * colour, kButterworthQ);
        return render(
            v, block, params_.gain(kSnareLevel) * 0.8f, params_.getf(kSnarePan) * 0.01f,
            [&] {
                const double hz = pitch * (1.0 + 0.5 * v.sweep);
                advance(v.phase[0], hz);
                advance(v.phase[1], hz * kSecondMode);
                const double skin = 0.65 * std::sin(2.0 * kPi * v.phase[0]) * v.body +
                                    0.35 * std::sin(2.0 * kPi * v.phase[1]) * v.second;
                const float hiss = v.filters[0].process(wide, static_cast<float>(v.random.next()));
                const double wires = 1.6 * static_cast<double>(v.filters[1].process(low, hiss)) * v.noise;
                v.body *= fall;
                v.second *= secondFall;
                v.sweep *= sweepFall;
                v.noise *= noiseFall;
                return (1.0 - mix) * 1.2 * skin + mix * wires;
            },
            [&] { return std::max(v.body, v.noise); });
    }

    // Several hands, never quite together: three short bursts of noise, then the room.
    float clap(Voice& v, const AudioBlock& block) {
        const double spread = params_.get(kClapSpread) * 0.001 * sampleRate_;
        const double fall = falling(params_.get(kClapDecay)), burst = 4.0 / spread;
        const SvfCoefficients band = filter(FilterType::BandPass, params_.get(kClapColour), 1.0);
        const SvfCoefficients low = filter(FilterType::HighPass, 0.5 * params_.get(kClapColour), kButterworthQ);
        return render(
            v, block, params_.gain(kClapLevel) * 1.6f, params_.getf(kClapPan) * 0.01f,
            [&] {
                const auto time = static_cast<double>(v.time);
                double envelope = v.body;
                if (time < 3.0 * spread)
                    envelope = std::exp(-burst * std::fmod(time, spread));
                else
                    v.body *= fall;
                const float hiss = v.filters[0].process(band, static_cast<float>(v.random.next()));
                return envelope * static_cast<double>(v.filters[1].process(low, hiss));
            },
            [&] { return v.body; });
    }

    double metal(Voice& v, double pitch) const {
        double sum = 0.0;
        for (size_t k = 0; k < std::size(kMetal); ++k) {
            const double step = std::min(0.45, kMetal[k] * pitch / sampleRate_);
            sum += squareWave(v.phase[k], step);
            v.phase[k] += step;
            if (v.phase[k] >= 1.0) v.phase[k] -= 1.0;
        }
        return sum / static_cast<double>(std::size(kMetal));
    }

    float hat(Voice& v, const AudioBlock& block) {
        const double pitch = 2.0 * std::exp2(params_.get(kHatPitch) / 12.0), mix = params_.get(kHatMetal) * 0.01;
        const double fall = falling(params_.get(v.hit.drum == Drum::ClosedHat ? kHatClosed : kHatOpen));
        const SvfCoefficients low = filter(FilterType::HighPass, params_.get(kHatColour), 0.9);
        return render(
            v, block, params_.gain(kHatLevel) * 0.6f, params_.getf(kHatPan) * 0.01f,
            [&] {
                const double source = mix * 4.0 * metal(v, pitch) + (1.0 - mix) * v.random.next();
                const float once = v.filters[0].process(low, static_cast<float>(source));
                const double x = static_cast<double>(v.filters[1].process(low, once)) * v.body;
                v.body *= fall;
                return x;
            },
            [&] { return v.body; });
    }

    float tom(Voice& v, const AudioBlock& block) {
        const double step = static_cast<double>(v.hit.tom) / 5.0;
        const double pitch = params_.get(kTomPitch) * std::exp2(params_.get(kTomRange) * step / 12.0);
        const double sweep = params_.get(kTomSweep) / 12.0, sweepFall = falling(90.0);
        // High toms are smaller and ring shorter.
        const double decay = params_.get(kTomDecay) * std::exp2(-0.5 * step);
        const double fall = falling(decay), secondFall = falling(decay * 0.4), clickFall = falling(20.0);
        const SvfCoefficients dull = filter(FilterType::LowPass, 2500.0, kButterworthQ);
        const auto pan = static_cast<float>((2.0 * step - 1.0) * params_.get(kTomSpread) * 0.01);
        return render(
            v, block, params_.gain(kTomLevel) * 0.6f, pan,
            [&] {
                const double hz = pitch * std::exp2(sweep * v.sweep);
                advance(v.phase[0], hz);
                advance(v.phase[1], hz * kSecondMode);
                const float stick = v.filters[0].process(dull, static_cast<float>(v.random.next()));
                const double x = 0.85 * std::sin(2.0 * kPi * v.phase[0]) * v.body +
                                 0.2 * std::sin(2.0 * kPi * v.phase[1]) * v.second +
                                 0.35 * static_cast<double>(stick) * v.click;
                v.body *= fall;
                v.second *= secondFall;
                v.sweep *= sweepFall;
                v.click *= clickFall;
                return x;
            },
            [&] { return v.body; });
    }

    // Two bands with their own lengths: the bright part lasts, the middle gives the hit its weight.
    float cymbal(Voice& v, const AudioBlock& block) {
        const double pitch = 2.6 * std::exp2(params_.get(kCymbalPitch) / 12.0), mix = params_.get(kCymbalMetal) * 0.01;
        const double colour = params_.get(kCymbalColour), fall = falling(params_.get(kCymbalDecay));
        const double middleFall = falling(params_.get(kCymbalDecay) * 0.35);
        const SvfCoefficients high = filter(FilterType::HighPass, 1.4 * colour, kButterworthQ);
        const SvfCoefficients middle = filter(FilterType::BandPass, 0.8 * colour, 1.0);
        return render(
            v, block, params_.gain(kCymbalLevel) * 0.6f, params_.getf(kCymbalPan) * 0.01f,
            [&] {
                const auto source = static_cast<float>(mix * 2.4 * metal(v, pitch) + (1.0 - mix) * v.random.next());
                const float bright = v.filters[1].process(high, v.filters[0].process(high, source));
                const float weight = v.filters[2].process(middle, source);
                const double x = static_cast<double>(bright) * v.body + 0.8 * static_cast<double>(weight) * v.second;
                v.body *= fall;
                v.second *= middleFall;
                return x;
            },
            [&] { return v.body; });
    }

    double sampleRate_ = 48000.0;
    uint64_t clock_ = 0;
    std::array<Voice, 24> voices_;
    Smoothed volume_;
};

// One pad per sound. Clicking one plays it and opens its page.
class PadsGraph final : public Graph {
public:
    float height() const override { return 58.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        for (size_t p = 0; p < kPadCount; ++p) {
            const Rect pad = rect(area, p);
            const bool selected = kPads[p].page == context.page;
            canvas.fillRect(pad, theme::background);
            const float level = std::clamp(1.0f + gainToDb(context.telemetry.meter(p)) / 48.0f, 0.0f, 1.0f);
            canvas.fillRect({pad.x, pad.bottom() - level * pad.h, pad.w, level * pad.h},
                            theme::accent.withAlpha(0.35f));
            canvas.strokeRect(pad, selected ? theme::accent : theme::track, 1.0f);
            canvas.text(pad.centerX(), pad.centerY() - 7.0f, kPads[p].name, 10.0f, theme::text, Align::Center);
            canvas.text(pad.centerX(), pad.centerY() + 8.0f, keyName(kPads[p].key), 10.0f, theme::muted, Align::Center);
        }
    }

    void pointerDown(const Pointer& pointer, Rect area, GraphContext& context) override {
        for (size_t p = 0; p < kPadCount; ++p)
            if (rect(area, p).contains(pointer.position)) {
                context.page = kPads[p].page;
                context.telemetry.pressKey(kPads[p].key);
            }
    }

    bool tick(GraphContext& context) override {
        float loudest = 0.0f;
        for (size_t p = 0; p < kPadCount; ++p) loudest = std::max(loudest, context.telemetry.meter(p));
        const bool moving = loudest > 0.0f || last_ > 0.0f;
        last_ = loudest;
        return moving;
    }

private:
    static Rect rect(Rect area, size_t pad) {
        const float w = (area.w - 4.0f) / static_cast<float>(kPadCount);
        return {area.x + 4.0f + static_cast<float>(pad) * w, area.y + 4.0f, w - 4.0f, area.h - 8.0f};
    }
    float last_ = 0.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.drums";
        p.name = "Beleth Drums";
        p.description = "Drum kit made from oscillators and noise";
        p.instrument = true;
        p.features = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_DRUM_MACHINE, CLAP_PLUGIN_FEATURE_DRUM};
        const auto add = [&p](const char* page, std::vector<ParamInfo> params) {
            for (ParamInfo& param : params) p.params.push_back(onPage(page, std::move(param)));
        };
        const auto semitones = [](Id id, const char* key, const char* name, double min, double max, double def) {
            return linear(id, key, name, min, max, def, Unit::Semitones);
        };
        add("Kick", {hertz(kKickPitch, "kick_pitch", "Pitch", 25.0, 150.0, 50.0),
                     semitones(kKickSweep, "kick_sweep", "Starts higher by", 0.0, 60.0, 28.0),
                     milliseconds(kKickSweepTime, "kick_sweep_time", "Falls in", 5.0, 400.0, 80.0),
                     milliseconds(kKickDecay, "kick_decay", "Decay", 50.0, 4000.0, 500.0),
                     percent(kKickClick, "kick_click", "Click", 0.0, 100.0, 30.0),
                     percent(kKickDrive, "kick_drive", "Drive", 0.0, 100.0, 20.0),
                     level(kKickLevel, "kick_level", "Level", -60.0, 6.0, 0.0)});
        add("Snare", {hertz(kSnarePitch, "snare_pitch", "Pitch", 100.0, 400.0, 185.0),
                      milliseconds(kSnareDecay, "snare_decay", "Decay", 30.0, 1000.0, 180.0),
                      percent(kSnareMix, "snare_mix", "Wires", 0.0, 100.0, 60.0),
                      hertz(kSnareColour, "snare_colour", "Wires colour", 1000.0, 10000.0, 4000.0),
                      milliseconds(kSnareNoiseDecay, "snare_noise_decay", "Wires decay", 30.0, 1500.0, 250.0),
                      level(kSnareLevel, "snare_level", "Level", -60.0, 6.0, 0.0),
                      linear(kSnarePan, "snare_pan", "Balance", -100.0, 100.0, 0.0, Unit::None)});
        add("Clap", {hertz(kClapColour, "clap_colour", "Colour", 500.0, 4000.0, 1200.0),
                     milliseconds(kClapSpread, "clap_spread", "Hands apart", 3.0, 30.0, 10.0),
                     milliseconds(kClapDecay, "clap_decay", "Decay", 30.0, 1500.0, 220.0),
                     level(kClapLevel, "clap_level", "Level", -60.0, 6.0, 0.0),
                     linear(kClapPan, "clap_pan", "Balance", -100.0, 100.0, 0.0, Unit::None)});
        add("Hats", {semitones(kHatPitch, "hat_pitch", "Pitch", -12.0, 12.0, 0.0),
                     hertz(kHatColour, "hat_colour", "Colour", 2000.0, 12000.0, 7000.0),
                     percent(kHatMetal, "hat_metal", "Metal", 0.0, 100.0, 60.0),
                     milliseconds(kHatClosed, "hat_closed", "Closed decay", 10.0, 400.0, 70.0),
                     milliseconds(kHatOpen, "hat_open", "Open decay", 50.0, 3000.0, 450.0),
                     level(kHatLevel, "hat_level", "Level", -60.0, 6.0, 0.0),
                     linear(kHatPan, "hat_pan", "Balance", -100.0, 100.0, 0.0, Unit::None)});
        add("Toms", {hertz(kTomPitch, "tom_pitch", "Lowest pitch", 40.0, 200.0, 80.0),
                     semitones(kTomRange, "tom_range", "Low to high", 0.0, 24.0, 14.0),
                     semitones(kTomSweep, "tom_sweep", "Starts higher by", 0.0, 24.0, 6.0),
                     milliseconds(kTomDecay, "tom_decay", "Decay", 50.0, 3000.0, 450.0),
                     level(kTomLevel, "tom_level", "Level", -60.0, 6.0, 0.0),
                     percent(kTomSpread, "tom_spread", "Left to right", 0.0, 100.0, 40.0)});
        add("Cymbal", {semitones(kCymbalPitch, "cymbal_pitch", "Pitch", -12.0, 12.0, 0.0),
                       hertz(kCymbalColour, "cymbal_colour", "Colour", 2000.0, 10000.0, 5000.0),
                       percent(kCymbalMetal, "cymbal_metal", "Metal", 0.0, 100.0, 45.0),
                       milliseconds(kCymbalDecay, "cymbal_decay", "Decay", 200.0, 8000.0, 2200.0),
                       level(kCymbalLevel, "cymbal_level", "Level", -60.0, 6.0, 0.0),
                       linear(kCymbalPan, "cymbal_pan", "Balance", -100.0, 100.0, 0.0, Unit::None)});
        p.params.push_back(percent(kVelocity, "velocity", "Velocity", 0.0, 100.0, 100.0));
        p.params.push_back(level(kVolume, "volume", "Volume", -60.0, 12.0, 0.0));
        p.presets = {
            {"Deep analogue",
             "Long low kick, thin snare and ringing metal hats: early hip hop",
             {{"kick_pitch", 48},
              {"kick_sweep", 14},
              {"kick_sweep_time", 40},
              {"kick_decay", 1100},
              {"kick_click", 15},
              {"kick_drive", 10},
              {"snare_pitch", 175},
              {"snare_decay", 130},
              {"snare_mix", 55},
              {"snare_colour", 5000},
              {"snare_noise_decay", 160},
              {"clap_colour", 1000},
              {"clap_decay", 300},
              {"hat_metal", 100},
              {"hat_colour", 7500},
              {"hat_closed", 55},
              {"tom_sweep", 3},
              {"tom_decay", 600},
              {"cymbal_metal", 100}}},
            {"Four on the floor",
             "A hard, short kick with a fast drop, for house and techno",
             {{"kick_pitch", 52},
              {"kick_sweep", 36},
              {"kick_sweep_time", 70},
              {"kick_decay", 380},
              {"kick_click", 55},
              {"kick_drive", 45},
              {"snare_pitch", 200},
              {"snare_mix", 70},
              {"snare_noise_decay", 200},
              {"clap_colour", 1300},
              {"clap_decay", 260},
              {"hat_metal", 35},
              {"hat_colour", 8000},
              {"hat_closed", 50},
              {"hat_open", 380},
              {"tom_sweep", 10}}},
            {"Acoustic-like",
             "Natural lengths and pitches, to write parts for a real kit",
             {{"kick_pitch", 62},     {"kick_sweep", 10},         {"kick_sweep_time", 30},
              {"kick_decay", 260},    {"kick_click", 60},         {"kick_drive", 0},
              {"snare_pitch", 190},   {"snare_decay", 160},       {"snare_mix", 65},
              {"snare_colour", 3200}, {"snare_noise_decay", 300}, {"hat_metal", 25},
              {"hat_colour", 6000},   {"hat_open", 700},          {"hat_pan", 25},
              {"tom_pitch", 85},      {"tom_range", 12},          {"tom_sweep", 2},
              {"tom_decay", 550},     {"tom_spread", 60},         {"cymbal_metal", 25},
              {"cymbal_decay", 3500}, {"cymbal_pan", -25}}},
            {"Long bass kick",
             "The kick is the bass line: tuned to F, with fast tight hats",
             {{"kick_pitch", 43.65},
              {"kick_sweep", 24},
              {"kick_sweep_time", 45},
              {"kick_decay", 2400},
              {"kick_click", 25},
              {"kick_drive", 60},
              {"snare_pitch", 210},
              {"snare_mix", 75},
              {"snare_colour", 5500},
              {"clap_decay", 180},
              {"hat_metal", 70},
              {"hat_colour", 9000},
              {"hat_closed", 35},
              {"hat_open", 250}}},
            {"Little rhythm box",
             "Short, thin and polite, like the first drum machines",
             {{"kick_pitch", 70},     {"kick_sweep", 4},      {"kick_sweep_time", 20},   {"kick_decay", 180},
              {"kick_click", 5},      {"kick_drive", 0},      {"snare_pitch", 260},      {"snare_decay", 60},
              {"snare_mix", 60},      {"snare_colour", 6500}, {"snare_noise_decay", 90}, {"clap_decay", 90},
              {"hat_metal", 60},      {"hat_colour", 9500},   {"hat_closed", 25},        {"hat_open", 140},
              {"tom_pitch", 130},     {"tom_sweep", 0},       {"tom_decay", 220},        {"cymbal_decay", 700},
              {"cymbal_colour", 7000}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<DrumsProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<PadsGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::drums
