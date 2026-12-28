// SPDX-License-Identifier: MIT
#pragma once

#include <vector>

#include "bsp/dsp/math.hpp"

namespace bsp {

class DelayLine {
public:
    void prepare(uint32_t maxDelay) {
        uint32_t size = 1;
        while (size < maxDelay + 5) size <<= 1;
        buffer_.assign(size, 0.0f);
        mask_ = size - 1;
        write_ = 0;
    }
    void reset() { std::fill(buffer_.begin(), buffer_.end(), 0.0f); }

    void push(float sample) { buffer_[++write_ & mask_] = sample; }
    // 0 is the sample that was just pushed.
    float read(uint32_t delay) const { return buffer_[(write_ - delay) & mask_]; }
    float readInterpolated(float delay) const {
        const auto whole = static_cast<uint32_t>(delay);
        const float fraction = delay - static_cast<float>(whole);
        const float a = read(whole), b = read(whole + 1);
        return a + fraction * (b - a);
    }
    // Third-order Lagrange interpolation, which keeps the treble of moving delays. Needs a delay of at least 1.
    float readCubic(float delay) const {
        const auto whole = static_cast<uint32_t>(delay);
        const float x = delay - static_cast<float>(whole);
        const float a = read(whole - 1), b = read(whole), c = read(whole + 1), d = read(whole + 2);
        return b * (1.0f + x) * (1.0f - x) * (1.0f - 0.5f * x) + c * x * (1.0f + x) * (1.0f - 0.5f * x) +
               x * (1.0f - x) * (a * (x - 2.0f) / 6.0f - d * (1.0f + x) / 6.0f);
    }
    uint32_t capacity() const { return mask_ > 3 ? mask_ - 3 : 0; }

private:
    std::vector<float> buffer_ = std::vector<float>(4, 0.0f);
    uint32_t mask_ = 3, write_ = 0;
};

// Whole-sample stereo delay used to line audio up with a detector that looks ahead.
class LookaheadDelay {
public:
    void prepare(uint32_t samples) {
        samples_ = samples;
        for (DelayLine& line : lines_) line.prepare(samples);
    }
    void reset() {
        for (DelayLine& line : lines_) line.reset();
    }
    void process(float& left, float& right) {
        lines_[0].push(left);
        lines_[1].push(right);
        left = lines_[0].read(samples_);
        right = lines_[1].read(samples_);
    }

private:
    DelayLine lines_[2];
    uint32_t samples_ = 0;
};

}  // namespace bsp
