// SPDX-License-Identifier: MIT
// A recording that can be played at any speed. Interpolates with a windowed sinc (J. O. Smith, "Digital Audio
// Resampling Home Page"), lowers its cutoff when playing faster, and reads from halved copies beyond twice the speed.
#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include "bsp/dsp/audio_file.hpp"
#include "bsp/dsp/math.hpp"

namespace bsp {

class PitchedSample {
public:
    // Not for the audio thread.
    explicit PitchedSample(const AudioData& audio) : frames_(audio.frames()), sampleRate_(audio.sampleRate) {
        kernels();
        if (frames_ == 0) return;
        Level first;
        for (size_t c = 0; c < std::min<size_t>(2, audio.channels.size()); ++c) {
            std::vector<float> padded(frames_ + 2 * kPadding, 0.0f);
            std::copy(audio.channels[c].begin(), audio.channels[c].end(), padded.begin() + kPadding);
            first.push_back(std::move(padded));
        }
        levels_.push_back(std::move(first));
        while (levels_.size() < kMaxLevels && levels_.back()[0].size() > 2 * kPadding + 256)
            levels_.push_back(halved(levels_.back()));
    }

    size_t frames() const { return frames_; }
    double sampleRate() const { return sampleRate_; }

    // How to read when moving on by `step` source frames per output sample.
    struct Speed {
        size_t level = 0, kernel = 0;
        double scale = 1.0;
    };
    Speed speed(double step) const {
        Speed s;
        while (step > 2.0 && s.level + 1 < levels_.size()) {
            ++s.level;
            step *= 0.5;
            s.scale *= 0.5;
        }
        if (step > 1.0)
            s.kernel = std::min<size_t>(kCutoffs - 1, static_cast<size_t>(std::ceil(4.0 * std::log2(step))));
        return s;
    }

    // Silent outside the recording.
    void read(double position, const Speed& speed, float& left, float& right) const {
        left = right = 0.0f;
        if (levels_.empty()) return;
        const Level& level = levels_[speed.level];
        const double at = position * speed.scale + static_cast<double>(kPadding);
        if (!(at >= kTaps) || at >= static_cast<double>(level[0].size() - kTaps)) return;
        const auto whole = static_cast<size_t>(at);
        const double phase = (at - static_cast<double>(whole)) * kPhases;
        const auto row = static_cast<size_t>(phase);
        const auto between = static_cast<float>(phase - static_cast<double>(row));
        const Kernel& kernel = kernels()[speed.kernel];
        const float *a = kernel[row].data(), *b = kernel[row + 1].data();
        const float* l = level[0].data() + whole - (kTaps / 2 - 1);
        const float* r = level.back().data() + whole - (kTaps / 2 - 1);
        // Eight sums side by side, which compilers turn into vector instructions.
        float sumLeft[8] = {}, sumRight[8] = {};
        for (size_t n = 0; n < kTaps; n += 8)
            for (size_t k = 0; k < 8; ++k) {
                const float weight = a[n + k] + between * (b[n + k] - a[n + k]);
                sumLeft[k] += weight * l[n + k];
                sumRight[k] += weight * r[n + k];
            }
        for (size_t k = 0; k < 8; ++k) {
            left += sumLeft[k];
            right += sumRight[k];
        }
    }

private:
    static constexpr size_t kTaps = 32, kPhases = 256, kCutoffs = 5, kPadding = 64, kMaxLevels = 12;
    using Level = std::vector<std::vector<float>>;                     // One or two channels, silence at both ends.
    using Kernel = std::array<std::array<float, kTaps>, kPhases + 1>;  // One row per position between two samples.

    static double bessel(double x) {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k) {
            term *= (0.5 * x / k) * (0.5 * x / k);
            sum += term;
        }
        return sum;
    }
    // Low-pass filter with its cutoff as a part of the sample rate, using a Kaiser window.
    static double lowPass(double distance, double cutoff, double halfWidth, double beta) {
        const double edge = distance / halfWidth;
        if (std::fabs(edge) >= 1.0) return 0.0;
        const double x = 2.0 * kPi * cutoff * distance;
        const double sinc = std::fabs(x) < 1e-9 ? 1.0 : std::sin(x) / x;
        return 2.0 * cutoff * sinc * bessel(beta * std::sqrt(1.0 - edge * edge)) / bessel(beta);
    }

    // Cutoffs a quarter of an octave apart, from just under half the sample rate to half of that.
    static const std::array<Kernel, kCutoffs>& kernels() {
        static const std::array<Kernel, kCutoffs> tables = [] {
            std::array<Kernel, kCutoffs> all;
            for (size_t c = 0; c < kCutoffs; ++c) {
                const double cutoff = 0.5 * std::exp2(-0.25 * static_cast<double>(c)) - 0.03;
                for (size_t row = 0; row <= kPhases; ++row) {
                    double sum = 0.0;
                    std::array<double, kTaps> weights;
                    for (size_t n = 0; n < kTaps; ++n) {
                        const double distance = static_cast<double>(n) - (kTaps / 2.0 - 1.0) -
                                                static_cast<double>(row) / static_cast<double>(kPhases);
                        weights[n] = lowPass(distance, cutoff, kTaps / 2.0, 6.8);
                        sum += weights[n];
                    }
                    for (size_t n = 0; n < kTaps; ++n) all[c][row][n] = static_cast<float>(weights[n] / sum);
                }
            }
            return all;
        }();
        return tables;
    }

    static Level halved(const Level& source) {
        constexpr int kHalf = 32;
        std::array<double, 2 * kHalf + 1> weights;
        double sum = 0.0;
        for (int n = -kHalf; n <= kHalf; ++n)
            sum += weights[static_cast<size_t>(n + kHalf)] = lowPass(n, 0.25, kHalf, 7.9);
        Level result;
        for (const std::vector<float>& in : source) {
            const auto frames = static_cast<std::ptrdiff_t>(in.size() - 2 * kPadding);
            std::vector<float> out(static_cast<size_t>((frames + 1) / 2) + 2 * kPadding, 0.0f);
            for (std::ptrdiff_t i = 0; i < (frames + 1) / 2; ++i) {
                double value = 0.0;
                for (int n = -kHalf; n <= kHalf; ++n)
                    value += weights[static_cast<size_t>(n + kHalf)] *
                             static_cast<double>(in[static_cast<size_t>(2 * i + n + static_cast<int>(kPadding))]);
                out[static_cast<size_t>(i) + kPadding] = static_cast<float>(value / sum);
            }
            result.push_back(std::move(out));
        }
        return result;
    }

    size_t frames_;
    double sampleRate_;
    std::vector<Level> levels_;
};

}  // namespace bsp
