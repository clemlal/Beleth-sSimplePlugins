// SPDX-License-Identifier: MIT
#pragma once

#include <cassert>
#include <vector>

#include "bsp/dsp/math.hpp"

namespace bsp {

// Real FFT for power-of-two sizes. Spectra are split into separate real and imaginary arrays of size/2 + 1 bins,
// which compilers vectorise well. The inverse is scaled, so inverse(forward(x)) == x.
class RealFft {
public:
    explicit RealFft(uint32_t size) : size_(size), half_(size / 2), re_(half_), im_(half_) {
        assert(size >= 4 && (size & (size - 1)) == 0);
        for (uint32_t i = 0; i < half_; ++i) {
            const double angle = -2.0 * kPi * i / size_;
            cos_.push_back(static_cast<float>(std::cos(angle)));
            sin_.push_back(static_cast<float>(std::sin(angle)));
        }
        reversed_.resize(half_);
        for (uint32_t i = 1; i < half_; ++i) reversed_[i] = (reversed_[i >> 1] >> 1) | ((i & 1) != 0 ? half_ >> 1 : 0);
        // Twiddles of every stage stored one after the other, so the inner loop reads them in order.
        for (uint32_t length = 2; length <= half_; length <<= 1)
            for (uint32_t k = 0; k < length / 2; ++k) {
                stageCos_.push_back(cos_[k * (size_ / length)]);
                stageSin_.push_back(sin_[k * (size_ / length)]);
            }
    }

    uint32_t size() const { return size_; }
    uint32_t bins() const { return half_ + 1; }

    void forward(const float* input, float* re, float* im) {
        for (uint32_t i = 0; i < half_; ++i) {
            re_[reversed_[i]] = input[2 * i];
            im_[reversed_[i]] = input[2 * i + 1];
        }
        transform();
        // Separate the spectra of the even and odd samples, then combine them.
        re[0] = re_[0] + im_[0];
        im[0] = 0.0f;
        re[half_] = re_[0] - im_[0];
        im[half_] = 0.0f;
        for (uint32_t k = 1; k < half_; ++k) {
            const uint32_t m = half_ - k;
            const float evenRe = 0.5f * (re_[k] + re_[m]), evenIm = 0.5f * (im_[k] - im_[m]);
            const float oddRe = 0.5f * (im_[k] + im_[m]), oddIm = 0.5f * (re_[m] - re_[k]);
            re[k] = evenRe + cos_[k] * oddRe - sin_[k] * oddIm;
            im[k] = evenIm + cos_[k] * oddIm + sin_[k] * oddRe;
        }
    }

    void inverse(const float* re, const float* im, float* output) {
        for (uint32_t k = 0; k < half_; ++k) {
            const uint32_t m = half_ - k;
            const float evenRe = 0.5f * (re[k] + re[m]), evenIm = 0.5f * (im[k] - im[m]);
            const float dRe = 0.5f * (re[k] - re[m]), dIm = 0.5f * (im[k] + im[m]);
            const float oddRe = dRe * cos_[k] + dIm * sin_[k], oddIm = dIm * cos_[k] - dRe * sin_[k];
            // Conjugated, so the forward transform computes the inverse.
            re_[reversed_[k]] = evenRe - oddIm;
            im_[reversed_[k]] = -(evenIm + oddRe);
        }
        transform();
        const float scale = 1.0f / static_cast<float>(half_);
        for (uint32_t i = 0; i < half_; ++i) {
            output[2 * i] = re_[i] * scale;
            output[2 * i + 1] = -im_[i] * scale;
        }
    }

private:
    void transform() {
        const float* twiddleCos = stageCos_.data();
        const float* twiddleSin = stageSin_.data();
        for (uint32_t length = 2; length <= half_; length <<= 1) {
            const uint32_t span = length / 2;
            for (uint32_t start = 0; start < half_; start += length) {
                float* re0 = re_.data() + start;
                float* im0 = im_.data() + start;
                float* re1 = re0 + span;
                float* im1 = im0 + span;
                for (uint32_t k = 0; k < span; ++k) {
                    const float tr = re1[k] * twiddleCos[k] - im1[k] * twiddleSin[k];
                    const float ti = re1[k] * twiddleSin[k] + im1[k] * twiddleCos[k];
                    re1[k] = re0[k] - tr;
                    im1[k] = im0[k] - ti;
                    re0[k] += tr;
                    im0[k] += ti;
                }
            }
            twiddleCos += span;
            twiddleSin += span;
        }
    }

    uint32_t size_, half_;
    std::vector<float> re_, im_, cos_, sin_, stageCos_, stageSin_;
    std::vector<uint32_t> reversed_;
};

}  // namespace bsp
