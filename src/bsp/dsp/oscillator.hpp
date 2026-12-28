// SPDX-License-Identifier: MIT
// Waves and noise. Phase runs from 0 to 1 and `step` is how far it moves per sample.
// Band-limiting: V. Valimaki and A. Huovilainen, "Antialiasing Oscillators in Subtractive Synthesis", IEEE SPM, 2007.
#pragma once

#include <cmath>
#include <cstdint>

namespace bsp {

// Correction that rounds off a waveform step, spread over the two samples around it.
inline double polyBlep(double phase, double step) {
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

// All waves start rising from zero phase, so mixing them adds up instead of cancelling.
inline double sawWave(double phase, double step) { return 1.0 - 2.0 * phase + polyBlep(phase, step); }

inline double squareWave(double phase, double step, double width = 0.5) {
    double p = phase - width;
    if (p < 0.0) p += 1.0;
    return (phase < width ? 1.0 : -1.0) + polyBlep(phase, step) - polyBlep(p, step);
}

// Rounds off the corners too: the integral of polyBlep.
inline double triangleWave(double phase, double step) {
    const auto corner = [step](double p) {
        const double distance = std::fabs(p < 0.5 ? p : p - 1.0) / step;
        const double rest = 1.0 - distance;
        return rest > 0.0 ? step * rest * rest * rest / 3.0 : 0.0;
    };
    double shifted = phase + 0.25;
    if (shifted >= 1.0) shifted -= 1.0;
    double top = shifted + 0.5;
    if (top >= 1.0) top -= 1.0;
    return 1.0 - 4.0 * std::fabs(shifted - 0.5) + 4.0 * (corner(shifted) - corner(top));
}

// Even noise between -1 and 1.
class NoiseSource {
public:
    explicit NoiseSource(uint32_t seed = 0x9E3779B9u) : state_(seed) {}
    double next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return static_cast<double>(static_cast<int32_t>(state_)) / 2147483648.0;
    }

private:
    uint32_t state_;
};

// Makes the average level (RMS) of that noise 1.
constexpr double kUniformToRms = 1.7320508075688772;

// White to pink: 3 dB less per octave, from alternating poles and zeros evenly spaced in octaves. White noise with an
// average level (RMS) of 1 comes out with an average level of 1.
class PinkFilter {
public:
    void prepare(double sampleRate) {
        constexpr double kLowest = 6.0;
        const double spacing = std::pow(0.5 * sampleRate / kLowest, 1.0 / kSections);
        for (int i = 0; i < kSections; ++i) {
            const double hz = kLowest * std::pow(spacing, i);
            poles_[i] = std::exp(-kTurn * hz / sampleRate);
            zeros_[i] = std::exp(-kTurn * hz * std::sqrt(spacing) / sampleRate);
        }
        // The average power of the response, summed over narrow bands that get wider with frequency.
        constexpr int kBands = 400;
        double power = 0.0, below = 0.0;
        for (int b = 0; b <= kBands; ++b) {
            const double above = 0.5 * sampleRate * std::pow(1e5, static_cast<double>(b) / kBands - 1.0);
            const double c = std::cos(kTurn * 0.5 * (below + above) / sampleRate);
            double response = 1.0;
            for (int i = 0; i < kSections; ++i)
                response *= (1.0 + zeros_[i] * zeros_[i] - 2.0 * zeros_[i] * c) /
                            (1.0 + poles_[i] * poles_[i] - 2.0 * poles_[i] * c);
            power += response * (above - below) / (0.5 * sampleRate);
            below = above;
        }
        gain_ = 1.0 / std::sqrt(power);
        reset();
    }
    void reset() {
        for (int i = 0; i < kSections; ++i) in_[i] = out_[i] = 0.0;
    }
    double process(double white) {
        double x = white * gain_;
        for (int i = 0; i < kSections; ++i) {
            const double y = x - zeros_[i] * in_[i] + poles_[i] * out_[i];
            in_[i] = x;
            out_[i] = y;
            x = y;
        }
        return x;
    }

private:
    static constexpr int kSections = 10;
    static constexpr double kTurn = 6.283185307179586;
    double gain_ = 1.0, poles_[kSections] = {}, zeros_[kSections] = {}, in_[kSections] = {}, out_[kSections] = {};
};

}  // namespace bsp
