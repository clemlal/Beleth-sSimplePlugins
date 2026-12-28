// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <memory>
#include <vector>

#include "bsp/dsp/fft.hpp"

namespace bsp {

struct Spectrum {
    std::vector<float> re, im;
    float power(size_t bin) const { return re[bin] * re[bin] + im[bin] * im[bin]; }
};

// Cuts a stereo signal into overlapping frames, hands their spectra to a function that may change them, and puts the
// result together again. The sound comes out exactly size() samples late.
class StereoStft {
public:
    // Size and overlap are powers of two, and overlap is at least 4.
    void prepare(uint32_t size, uint32_t overlap) {
        fft_ = std::make_unique<RealFft>(size);
        hop_ = size / overlap;
        window_.resize(size);
        // A Hann window on the way in and on the way out. Their squares add up to 3/8 of the overlap.
        for (uint32_t i = 0; i < size; ++i) window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / size));
        scale_ = 8.0f / (3.0f * static_cast<float>(overlap));
        frame_.assign(size, 0.0f);
        for (size_t c = 0; c < 2; ++c) {
            input_[c].assign(size, 0.0f);
            output_[c].assign(size, 0.0f);
            spectra_[c].re.assign(fft_->bins(), 0.0f);
            spectra_[c].im.assign(fft_->bins(), 0.0f);
        }
        reset();
    }
    void reset() {
        for (size_t c = 0; c < 2; ++c) {
            std::fill(input_[c].begin(), input_[c].end(), 0.0f);
            std::fill(output_[c].begin(), output_[c].end(), 0.0f);
        }
        position_ = filled_ = 0;
    }
    uint32_t size() const { return fft_ == nullptr ? 0 : fft_->size(); }
    uint32_t bins() const { return fft_->bins(); }
    uint32_t hop() const { return hop_; }
    // Power of white noise of unit level in one bin, which makes levels independent of the size.
    double noisePower() const { return 0.375 * size(); }
    // The delayed input, to mix with the result.
    float dry(size_t channel) const { return dry_[channel]; }

    template <typename Function>
    void process(float& left, float& right, Function onFrame) {
        float* samples[2] = {&left, &right};
        for (size_t c = 0; c < 2; ++c) {
            dry_[c] = input_[c][position_];
            input_[c][position_] = *samples[c];
            *samples[c] = output_[c][position_];
            output_[c][position_] = 0.0f;
        }
        position_ = (position_ + 1) & (size() - 1);
        if (++filled_ < hop_) return;
        filled_ = 0;
        for (size_t c = 0; c < 2; ++c) {
            for (uint32_t i = 0; i < size(); ++i) frame_[i] = window_[i] * input_[c][(position_ + i) & (size() - 1)];
            fft_->forward(frame_.data(), spectra_[c].re.data(), spectra_[c].im.data());
        }
        onFrame(spectra_);
        for (size_t c = 0; c < 2; ++c) {
            fft_->inverse(spectra_[c].re.data(), spectra_[c].im.data(), frame_.data());
            for (uint32_t i = 0; i < size(); ++i)
                output_[c][(position_ + i) & (size() - 1)] += scale_ * window_[i] * frame_[i];
        }
    }

private:
    std::unique_ptr<RealFft> fft_;
    std::vector<float> window_, frame_, input_[2], output_[2];
    std::array<Spectrum, 2> spectra_;
    float dry_[2] = {};
    float scale_ = 1.0f;
    uint32_t hop_ = 1, position_ = 0, filled_ = 0;
};

}  // namespace bsp
