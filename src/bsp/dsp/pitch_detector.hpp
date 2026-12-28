// SPDX-License-Identifier: MIT
// Finds the pitch of one voice or instrument. Method: P. McLeod and G. Wyvill, "A Smarter Way to Find Pitch", ICMC
// 2005.
#pragma once

#include <memory>
#include <vector>

#include "bsp/dsp/fft.hpp"

namespace bsp {

class PitchDetector {
public:
    struct Result {
        double period = 0.0;   // In samples, 0 when there is no pitch.
        double clarity = 0.0;  // 1 for a perfectly repeating wave.
    };

    void prepare(double sampleRate, double lowestHz, double highestHz) {
        longest_ = static_cast<uint32_t>(std::ceil(sampleRate / lowestHz)) + 2;
        shortest_ = std::max(2u, static_cast<uint32_t>(sampleRate / highestHz));
        window_ = 2 * longest_;
        uint32_t size = 4;
        while (size < window_ + longest_ + 2) size *= 2;
        fft_ = std::make_unique<RealFft>(size);
        history_.assign(window_, 0.0f);
        buffer_.assign(size, 0.0f);
        re_.assign(fft_->bins(), 0.0f);
        im_.assign(fft_->bins(), 0.0f);
        similarity_.assign(longest_ + 2, 0.0f);
        reset();
    }
    void reset() {
        std::fill(history_.begin(), history_.end(), 0.0f);
        position_ = 0;
    }
    uint32_t window() const { return window_; }
    void push(float sample) {
        history_[position_] = sample;
        position_ = position_ + 1 == window_ ? 0 : position_ + 1;
    }

    Result detect() {
        double energy = 0.0;
        for (uint32_t i = 0; i < window_; ++i) {
            const uint32_t at = position_ + i;
            buffer_[i] = history_[at >= window_ ? at - window_ : at];
            energy += static_cast<double>(buffer_[i]) * static_cast<double>(buffer_[i]);
        }
        if (energy < 1e-7 * window_) return {};  // Below -70 dB.

        // For every distance, how alike the sound and its delayed copy are, from -1 to 1.
        double sum = 2.0 * energy;
        std::vector<float>& wave = buffer_;
        std::vector<float>& alike = similarity_;
        const uint32_t distances = longest_ + 1;
        // Energies first, because the transform reuses the buffer.
        for (uint32_t t = 0; t <= distances; ++t) {
            if (t > 0)
                sum -= static_cast<double>(wave[t - 1]) * static_cast<double>(wave[t - 1]) +
                       static_cast<double>(wave[window_ - t]) * static_cast<double>(wave[window_ - t]);
            alike[t] = static_cast<float>(std::max(sum, 1e-12));
        }
        std::fill(wave.begin() + window_, wave.end(), 0.0f);
        fft_->forward(wave.data(), re_.data(), im_.data());
        for (size_t k = 0; k < re_.size(); ++k) {
            re_[k] = re_[k] * re_[k] + im_[k] * im_[k];
            im_[k] = 0.0f;
        }
        fft_->inverse(re_.data(), im_.data(), wave.data());
        for (uint32_t t = 0; t <= distances; ++t) alike[t] = 2.0f * wave[t] / alike[t];

        // One candidate per hump: its top. The first one nearly as high as the best is the period.
        double best = 0.0;
        for (const bool choose : {false, true}) {
            uint32_t t = 1;
            while (t < distances && alike[t] > 0.0f) ++t;  // Leave the hump around zero.
            while (t < distances) {
                while (t < distances && alike[t] <= 0.0f) ++t;
                uint32_t top = t;
                for (; t < distances && alike[t] > 0.0f; ++t)
                    if (alike[t] > alike[top]) top = t;
                if (top < shortest_ || top >= distances || top < 1) continue;
                const auto a = static_cast<double>(alike[top - 1]), b = static_cast<double>(alike[top]),
                           c = static_cast<double>(alike[top + 1]);
                const double bend = a - 2.0 * b + c;
                const double offset = std::fabs(bend) > 1e-12 ? std::clamp(0.5 * (a - c) / bend, -0.5, 0.5) : 0.0;
                const double height = b - 0.25 * (a - c) * offset;
                if (!choose)
                    best = std::max(best, height);
                else if (height >= 0.93 * best)
                    return {static_cast<double>(top) + offset, height};
            }
        }
        return {};
    }

private:
    std::unique_ptr<RealFft> fft_;
    std::vector<float> history_, buffer_, re_, im_, similarity_;
    uint32_t longest_ = 0, shortest_ = 0, window_ = 0, position_ = 0;
};

}  // namespace bsp
