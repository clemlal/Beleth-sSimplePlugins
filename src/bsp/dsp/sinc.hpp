// SPDX-License-Identifier: MIT
// Reads a sound between its samples, with a windowed sinc (J. O. Smith, "Digital Audio Resampling Home Page").
#pragma once

#include <array>
#include <cstddef>

#include "bsp/dsp/math.hpp"

namespace bsp {

// Low-pass filter with its cutoff as a part of the sample rate, using a Kaiser window.
class LowPassKernel {
public:
    LowPassKernel(double halfWidth, double beta) : halfWidth_(halfWidth), beta_(beta), scale_(1.0 / bessel(beta)) {}
    double operator()(double distance, double cutoff) const {
        const double edge = distance / halfWidth_;
        if (std::fabs(edge) >= 1.0) return 0.0;
        const double x = 2.0 * kPi * cutoff * distance;
        const double sinc = std::fabs(x) < 1e-9 ? 1.0 : std::sin(x) / x;
        return 2.0 * cutoff * sinc * bessel(beta_ * std::sqrt(1.0 - edge * edge)) * scale_;
    }

private:
    static double bessel(double x) {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k) {
            term *= (0.5 * x / k) * (0.5 * x / k);
            sum += term;
        }
        return sum;
    }
    double halfWidth_, beta_, scale_;
};

class SincReader {
public:
    static constexpr size_t kTaps = 32;
    // Samples needed before and including the one at the whole position.
    static constexpr size_t kBefore = kTaps / 2;

    // Ask for it once outside the audio thread, so that the tables exist.
    static const SincReader& get() {
        static const SincReader reader;
        return reader;
    }

    // Which cutoff avoids aliasing when moving on by `step` samples, up to 2.
    static size_t cutoffFor(double step) {
        return step <= 1.0 ? 0 : std::min<size_t>(kCutoffs - 1, static_cast<size_t>(std::ceil(4.0 * std::log2(step))));
    }

    // Both pointers are at the first of the 32 samples around the position. `fraction` is from 0 up to 1.
    void read(size_t cutoff, double fraction, const float* l, const float* r, float& left, float& right) const {
        const double phase = fraction * kPhases;
        const auto row = static_cast<size_t>(phase);
        const auto between = static_cast<float>(phase - static_cast<double>(row));
        const float *a = tables_[cutoff][row].data(), *b = tables_[cutoff][row + 1].data();
        // Eight sums side by side, which compilers turn into vector instructions.
        float sumLeft[8] = {}, sumRight[8] = {};
        for (size_t n = 0; n < kTaps; n += 8)
            for (size_t k = 0; k < 8; ++k) {
                const float weight = a[n + k] + between * (b[n + k] - a[n + k]);
                sumLeft[k] += weight * l[n + k];
                sumRight[k] += weight * r[n + k];
            }
        left = right = 0.0f;
        for (size_t k = 0; k < 8; ++k) {
            left += sumLeft[k];
            right += sumRight[k];
        }
    }

private:
    static constexpr size_t kPhases = 256, kCutoffs = 5;

    // Cutoffs a quarter of an octave apart, from just under half the sample rate to half of that.
    SincReader() {
        const LowPassKernel kernel(kTaps / 2.0, 6.8);
        for (size_t c = 0; c < kCutoffs; ++c) {
            const double cutoff = 0.5 * std::exp2(-0.25 * static_cast<double>(c)) - 0.03;
            for (size_t row = 0; row <= kPhases; ++row) {
                double sum = 0.0;
                std::array<double, kTaps> weights;
                for (size_t n = 0; n < kTaps; ++n) {
                    const double distance = static_cast<double>(n) - (kTaps / 2.0 - 1.0) -
                                            static_cast<double>(row) / static_cast<double>(kPhases);
                    weights[n] = kernel(distance, cutoff);
                    sum += weights[n];
                }
                for (size_t n = 0; n < kTaps; ++n) tables_[c][row][n] = static_cast<float>(weights[n] / sum);
            }
        }
    }

    // One row per position between two samples.
    std::array<std::array<std::array<float, kTaps>, kPhases + 1>, kCutoffs> tables_;
};

}  // namespace bsp
