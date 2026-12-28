// SPDX-License-Identifier: MIT
// Pitch shifter with two voices, for any material. Moves the peaks of the spectrum and keeps the phases around each
// peak together: J. Laroche and M. Dolson, "New Phase-Vocoder Techniques for Pitch-Shifting, Harmonizing and Other
// Exotic Effects", IEEE WASPAA, 1999.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/stft.hpp"

namespace bsp::pitch {

namespace {

constexpr size_t kVoices = 2;
constexpr uint32_t kOverlap = 8;
enum Id : uint32_t { kFormants = 1, kQuality, kDry };
enum VoiceId : uint32_t { kOn, kSemitones, kCents, kLevel, kPan };
constexpr uint32_t voiceParam(size_t voice, VoiceId id) { return 100 * (static_cast<uint32_t>(voice) + 1) + id; }

// Frames of 21, 43 or 85 ms.
uint32_t frameSize(int quality, double sampleRate) {
    uint32_t size = 1024u << quality;
    for (double rate = sampleRate; rate > 64000.0; rate *= 0.5) size *= 2;
    return size;
}

double wrapPhase(double phase) { return phase - 2.0 * kPi * std::round(phase / (2.0 * kPi)); }

// The slow shape of a spectrum, which carries the vowels of a voice. Keeps the first part of the cepstrum, and repeats
// until the shape runs over the harmonics and not through the gaps between them: A. Roebel and X. Rodet, "Efficient
// Spectral Envelope Estimation and Its Application to Pitch Shifting and Envelope Preservation", DAFx 2005.
class EnvelopeFinder {
public:
    void prepare(uint32_t size, double sampleRate) {
        fft_ = std::make_unique<RealFft>(size);
        cepstrum_.assign(size, 0.0f);
        zeros_.assign(fft_->bins(), 0.0f);
        unused_.assign(fft_->bins(), 0.0f);
        sampleRate_ = sampleRate;
        reset();
    }
    void reset() { keep_ = 0.0022 * sampleRate_; }

    // Logarithms in, logarithms out. Changes the spectrum on the way.
    void find(std::vector<float>& spectrum, std::vector<float>& envelope) {
        constexpr int kRounds = 5;
        for (int round = 0; round < kRounds; ++round) {
            if (round > 0)
                for (size_t k = 0; k < spectrum.size(); ++k) spectrum[k] = std::max(spectrum[k], envelope[k]);
            fft_->inverse(spectrum.data(), zeros_.data(), cepstrum_.data());
            if (round == 0) chooseDetail();
            const size_t size = cepstrum_.size();
            for (size_t i = 0; i < size; ++i) {
                const double distance = static_cast<double>(std::min(i, size - i)) / keep_;
                if (distance > 1.0)
                    cepstrum_[i] = 0.0f;
                else if (distance > 0.7)
                    cepstrum_[i] *= static_cast<float>(0.5 + 0.5 * std::cos(kPi * (distance - 0.7) / 0.3));
            }
            fft_->forward(cepstrum_.data(), envelope.data(), unused_.data());
        }
    }

private:
    // The harmonics of a note show up as a peak at its period. Anything up to half of that belongs to the envelope.
    void chooseDetail() {
        const auto from = static_cast<size_t>(0.00125 * sampleRate_), to = static_cast<size_t>(0.0125 * sampleRate_);
        const auto begin = cepstrum_.begin(),
                   end = begin + static_cast<std::ptrdiff_t>(std::min(to, cepstrum_.size() / 2));
        const auto peak = std::max_element(begin + static_cast<std::ptrdiff_t>(from), end);
        if (*peak < 0.1f) return;
        keep_ += 0.3 * (0.6 * static_cast<double>(peak - begin) - keep_);
    }

    std::unique_ptr<RealFft> fft_;
    std::vector<float> cepstrum_, zeros_, unused_;
    double sampleRate_ = 48000.0, keep_ = 1.0;
};

class PitchProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        const uint32_t size = latency(sampleRate);
        stft_.prepare(size, kOverlap);
        envelopeFinder_.prepare(size, sampleRate);
        const size_t bins = stft_.bins();
        power_.assign(bins, 0.0f);
        logarithm_.assign(bins, 0.0f);
        envelope_.assign(bins, 0.0f);
        for (Spectrum* s : {&previous_[0], &previous_[1], &shifted_[0], &shifted_[1]}) {
            s->re.assign(bins, 0.0f);
            s->im.assign(bins, 0.0f);
        }
        for (std::vector<double>& r : rotation_) r.assign(bins, 0.0);
        peaks_.assign(bins, Peak());
        dry_.prepare(sampleRate);
    }

    void reset() override {
        stft_.reset();
        for (Spectrum* s : {&previous_[0], &previous_[1]}) {
            std::fill(s->re.begin(), s->re.end(), 0.0f);
            std::fill(s->im.begin(), s->im.end(), 0.0f);
        }
        for (std::vector<double>& r : rotation_) std::fill(r.begin(), r.end(), 0.0);
        envelopeFinder_.reset();
        std::fill(power_.begin(), power_.end(), 0.0f);
        dry_.setTarget(params_.gain(kDry));
        dry_.snap();
    }

    uint32_t latency(double sampleRate) const override { return frameSize(params_.geti(kQuality), sampleRate); }
    uint32_t tail() const override { return stft_.size(); }

    void process(const AudioBlock& block) override {
        dry_.setTarget(params_.gain(kDry));
        for (uint32_t i = 0; i < block.frames; ++i) {
            float left = block.in[0][i], right = block.in[1][i];
            stft_.process(left, right, [this](std::array<Spectrum, 2>& spectra) { frame(spectra); });
            const float dry = dry_.next();
            block.out[0][i] = left + dry * stft_.dry(0);
            block.out[1][i] = right + dry * stft_.dry(1);
        }
    }

private:
    struct Peak {
        size_t bin = 0, end = 0;  // Everything from the end of the peak before up to here moves along with it.
        double advance = 0.0;     // Its frequency, in radians per hop.
    };

    void frame(std::array<Spectrum, 2>& spectra) {
        const size_t bins = stft_.bins();
        double rise = 0.0, total = 0.0;
        for (size_t k = 0; k < bins; ++k) {
            const float now = spectra[0].power(k) + spectra[1].power(k);
            // Compares magnitudes, so that one loud note does not hide a hit.
            const double magnitude = std::sqrt(static_cast<double>(now)),
                         before = std::sqrt(static_cast<double>(power_[k]));
            rise += std::max(0.0, magnitude - before);
            total += magnitude;
            power_[k] = now;
        }
        // At the start of a hit the phases go back to those of the input, which keeps it sharp.
        const bool hit = total > 1e-9 && rise > 0.45 * total;

        const size_t count = findPeaks(spectra);
        const bool keepFormants = params_.on(kFormants);
        if (keepFormants) {
            for (size_t k = 0; k < bins; ++k) logarithm_[k] = 0.5f * std::log(power_[k] + 1e-12f);
            envelopeFinder_.find(logarithm_, envelope_);
        }
        for (Spectrum& s : shifted_) {
            std::fill(s.re.begin(), s.re.end(), 0.0f);
            std::fill(s.im.begin(), s.im.end(), 0.0f);
        }
        for (size_t v = 0; v < kVoices; ++v)
            if (params_.on(voiceParam(v, kOn))) addVoice(v, spectra, count, hit, keepFormants);
        for (size_t c = 0; c < 2; ++c) {
            // The spectra of this frame become those of the frame before.
            std::swap(previous_[c], spectra[c]);
            std::swap(spectra[c], shifted_[c]);
        }
    }

    size_t findPeaks(const std::array<Spectrum, 2>& spectra) {
        const size_t bins = stft_.bins();
        const double hopPerBin = 2.0 * kPi * stft_.hop() / stft_.size();
        size_t count = 0;
        for (size_t k = 1; k + 2 < bins; ++k) {
            const float p = power_[k];
            if (p < 1e-14f || p <= power_[k - 1] || p < power_[k + 1] || (k > 1 && p <= power_[k - 2]) ||
                p < power_[k + 2])
                continue;
            // The quietest bin between two peaks separates them.
            if (count > 0) {
                Peak& last = peaks_[count - 1];
                size_t lowest = last.bin;
                for (size_t b = last.bin; b < k; ++b)
                    if (power_[b] < power_[lowest]) lowest = b;
                last.end = lowest + 1;
            }
            // The louder side tells the frequency: how far its phase went since the frame before.
            const size_t c = spectra[0].power(k) >= spectra[1].power(k) ? 0 : 1;
            const auto re = static_cast<double>(spectra[c].re[k]), im = static_cast<double>(spectra[c].im[k]);
            const auto oldRe = static_cast<double>(previous_[c].re[k]), oldIm = static_cast<double>(previous_[c].im[k]);
            const double turned = std::atan2(im * oldRe - re * oldIm, re * oldRe + im * oldIm);
            const double expected = hopPerBin * static_cast<double>(k);
            peaks_[count++] = {k, bins, expected + wrapPhase(turned - expected)};
        }
        return count;
    }

    void addVoice(size_t v, const std::array<Spectrum, 2>& spectra, size_t count, bool hit, bool keepFormants) {
        const double semitones = params_.get(voiceParam(v, kSemitones)) + 0.01 * params_.get(voiceParam(v, kCents));
        const double ratio = std::exp2(semitones / 12.0);
        const float level = params_.gain(voiceParam(v, kLevel)), pan = params_.getf(voiceParam(v, kPan)) * 0.01f;
        const float gains[2] = {level * std::min(1.0f, 1.0f - pan), level * std::min(1.0f, 1.0f + pan)};
        const auto bins = static_cast<int64_t>(stft_.bins());
        const double binsPerAdvance = stft_.size() / (2.0 * kPi * stft_.hop());
        std::vector<double>& rotation = rotation_[v];
        size_t begin = 0;
        for (size_t p = 0; p < count; ++p) {
            const Peak& peak = peaks_[p];
            const double move = (ratio - 1.0) * peak.advance;
            const double turn = hit ? 0.0 : wrapPhase(rotation[peak.bin] + move);
            // A move that ends between two bins is shared by both. That makes the ends of the frame quieter, which
            // the last factor makes up for.
            const double wanted = move * binsPerAdvance, whole = std::floor(wanted), part = wanted - whole;
            const auto shift = static_cast<int64_t>(whole);
            const double size = 1.0 + 0.418 * part * (1.0 - part);
            // Frames turn around their middle, so every other bin changes the sign.
            const double first = ((shift & 1) != 0 ? -size : size) * (1.0 - part), second = first * part / (part - 1.0);
            const auto c = static_cast<float>(std::cos(turn)), s = static_cast<float>(std::sin(turn));
            for (size_t k = begin; k < peak.end; ++k) {
                rotation[k] = turn;
                const int64_t to = static_cast<int64_t>(k) + shift;
                if (to <= -bins || to >= bins - 2) continue;
                const float formant =
                    keepFormants
                        ? std::exp(std::clamp(envelope_[static_cast<size_t>(std::abs(to))] - envelope_[k], -3.5f, 3.5f))
                        : 1.0f;
                for (size_t side = 0; side < 2; ++side) {
                    const float gain = gains[side] * formant;
                    const float re = gain * (spectra[side].re[k] * c - spectra[side].im[k] * s);
                    const float im = gain * (spectra[side].re[k] * s + spectra[side].im[k] * c);
                    add(shifted_[side], to, static_cast<float>(first) * re, static_cast<float>(first) * im);
                    add(shifted_[side], to + 1, static_cast<float>(second) * re, static_cast<float>(second) * im);
                }
            }
            begin = peak.end;
        }
    }

    // What is pushed below zero comes back mirrored, like in every real signal.
    static void add(Spectrum& s, int64_t bin, float re, float im) {
        const auto b = static_cast<size_t>(std::abs(bin));
        s.re[b] += bin == 0 ? 2.0f * re : re;
        s.im[b] += bin > 0 ? im : bin < 0 ? -im : 0.0f;
    }

    double sampleRate_ = 48000.0;
    StereoStft stft_;
    EnvelopeFinder envelopeFinder_;
    std::vector<float> power_, logarithm_, envelope_;
    Spectrum previous_[2], shifted_[2];
    std::vector<double> rotation_[kVoices];
    std::vector<Peak> peaks_;
    Smoothed dry_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.pitch";
        p.name = "Beleth Pitch";
        p.description = "Pitch shifter with two voices";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_PITCH_SHIFTER};
        for (size_t v = 0; v < kVoices; ++v) {
            const std::string number = std::to_string(v + 1), key = "voice" + number + "_";
            for (ParamInfo param : {
                     toggle(voiceParam(v, kOn), "on", "On", v == 0),
                     integer(voiceParam(v, kSemitones), "semitones", "Semitones", -24, 24, 0, Unit::Semitones),
                     linear(voiceParam(v, kCents), "cents", "Fine", -100.0, 100.0, 0.0, Unit::Cents),
                     level(voiceParam(v, kLevel), "level", "Level", -60.0, 6.0, 0.0),
                     linear(voiceParam(v, kPan), "pan", "Balance", -100.0, 100.0, 0.0, Unit::None),
                 }) {
                param.key = key + param.key;
                p.params.push_back(onPage("Voice " + number, param));
            }
        }
        p.params.push_back(level(kDry, "dry", "Dry", -60.0, 6.0, -60.0));
        p.params.push_back(toggle(kFormants, "formants", "Keep formants", false));
        p.params.push_back(choice(kQuality, "quality", "Quality", {"Fast", "Normal", "Fine"}, 1));
        p.presets = {
            {"Octave below",
             "Mixed under the original, for bass and guitar",
             {{"voice1_semitones", -12}, {"voice1_level", -4}, {"dry", 0}}},
            {"Octave above",
             "Shine for pads, guitars and choirs",
             {{"voice1_semitones", 12}, {"voice1_level", -9}, {"dry", 0}}},
            {"Wide",
             "9 cents up on the left and down on the right, the studio classic",
             {{"voice1_cents", 9},
              {"voice1_pan", -100},
              {"voice1_level", -6},
              {"voice2_on", true},
              {"voice2_cents", -9},
              {"voice2_pan", 100},
              {"voice2_level", -6},
              {"dry", 0},
              {"quality", "Fast"}}},
            {"Fifth and octave",
             "Turns one note into a power chord",
             {{"voice1_semitones", 7},
              {"voice1_level", -5},
              {"voice2_on", true},
              {"voice2_semitones", 12},
              {"voice2_level", -8},
              {"dry", -2}}},
            {"Whole tone down",
             "For a song that is too high to sing",
             {{"voice1_semitones", -2}, {"formants", true}, {"quality", "Fine"}}},
            {"Deep voice", "Formants move too, so the speaker sounds bigger", {{"voice1_semitones", -5}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<PitchProcessor>(s, t); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::pitch
