// SPDX-License-Identifier: MIT
// Building blocks shared by the compressors. Design follows D. Giannoulis, M. Massberg and J. D. Reiss,
// "Digital Dynamic Range Compressor Design - A Tutorial and Analysis", J. Audio Eng. Soc. 60(6), 2012.
#pragma once

#include <vector>

#include "bsp/dsp/math.hpp"

namespace bsp {

// Static curve: how many dB to turn down (zero or negative) for a given input level.
inline float compressorGainDb(float levelDb, float thresholdDb, float ratio, float kneeDb) {
    const float slope = 1.0f / ratio - 1.0f;
    const float over = levelDb - thresholdDb;
    if (2.0f * over <= -kneeDb) return 0.0f;
    if (2.0f * over < kneeDb) {
        const float x = over + kneeDb * 0.5f;
        return slope * x * x / (2.0f * kneeDb);
    }
    return slope * over;
}

// Level detector: instantaneous peak, or a running RMS when a window is set.
class LevelDetector {
public:
    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        windowMs_ = -1.0;
        reset();
    }
    void reset() { meanSquare_ = 0.0f; }
    void setWindow(double ms) {
        if (ms == windowMs_) return;
        windowMs_ = ms;
        coefficient_ = smoothingCoefficient(ms, sampleRate_);
    }
    float processDb(float left, float right) {
        if (windowMs_ <= 0.0) return gainToDb(std::max(std::fabs(left), std::fabs(right)));
        meanSquare_ += coefficient_ * (std::max(left * left, right * right) - meanSquare_);
        return 0.5f * gainToDb(meanSquare_);
    }

private:
    double sampleRate_ = 48000.0, windowMs_ = -1.0;
    float coefficient_ = 1.0f, meanSquare_ = 0.0f;
};

// Attack and release in the decibel domain ("smooth decoupled" topology of the paper above).
class GainSmoother {
public:
    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        attackMs_ = releaseMs_ = -1.0;
        reset();
    }
    void reset() { held_ = smoothed_ = 0.0f; }
    void set(double attackMs, double releaseMs) {
        if (attackMs != attackMs_) attack_ = smoothingCoefficient(attackMs, sampleRate_);
        if (releaseMs != releaseMs_) release_ = smoothingCoefficient(releaseMs, sampleRate_);
        attackMs_ = attackMs;
        releaseMs_ = releaseMs;
    }
    // Takes and returns gain in dB, zero or negative.
    float process(float gainDb) {
        held_ = std::min(gainDb, held_ + release_ * (gainDb - held_));
        smoothed_ += attack_ * (held_ - smoothed_);
        return smoothed_;
    }

private:
    double sampleRate_ = 48000.0, attackMs_ = -1.0, releaseMs_ = -1.0;
    float attack_ = 1.0f, release_ = 1.0f, held_ = 0.0f, smoothed_ = 0.0f;
};

// Gain for a brickwall limiter. Takes the gain each sample needs, returns a smooth gain that, applied `length - 1`
// samples later, is never higher than what that sample needed: a sliding minimum, an instant-attack release, then a
// moving average over the same window.
class LookaheadGain {
public:
    void prepare(uint32_t length) {
        length_ = std::max(1u, length);
        minimumValues_.assign(length_, 1.0f);
        minimumTimes_.assign(length_, 0);
        average_.assign(length_, 1.0f);
        reset();
    }
    void reset() {
        first_ = count_ = averageIndex_ = 0;
        time_ = 0;
        released_ = 1.0f;
        std::fill(average_.begin(), average_.end(), 1.0f);
        sum_ = static_cast<double>(length_);
    }
    void setRelease(float coefficient) { release_ = coefficient; }

    float process(float needed) {
        // Sliding minimum with a queue of increasing values.
        while (count_ > 0 && minimumValues_[(first_ + count_ - 1) % length_] >= needed) --count_;
        if (count_ > 0 && time_ - minimumTimes_[first_] >= length_) {
            first_ = (first_ + 1) % length_;
            --count_;
        }
        const uint32_t last = (first_ + count_) % length_;
        minimumValues_[last] = needed;
        minimumTimes_[last] = time_++;
        ++count_;

        released_ = std::min(minimumValues_[first_], released_ + release_ * (minimumValues_[first_] - released_));

        sum_ += static_cast<double>(released_) - static_cast<double>(average_[averageIndex_]);
        average_[averageIndex_] = released_;
        if (++averageIndex_ == length_) {
            averageIndex_ = 0;
            sum_ = 0.0;  // Rebuild now and then so rounding errors cannot pile up.
            for (const float v : average_) sum_ += static_cast<double>(v);
        }
        return static_cast<float>(sum_ / static_cast<double>(length_));
    }

private:
    uint32_t length_ = 1, first_ = 0, count_ = 0, averageIndex_ = 0, time_ = 0;
    std::vector<float> minimumValues_{1.0f}, average_{1.0f};
    std::vector<uint32_t> minimumTimes_{0};
    float released_ = 1.0f, release_ = 1.0f;
    double sum_ = 1.0;
};

// Estimates the signal between samples at four times the rate, as true-peak meters do (ITU-R BS.1770, annex 2).
class TruePeakDetector {
public:
    static constexpr uint32_t kTaps = 16;
    static constexpr uint32_t kDelay = kTaps / 2;  // The result describes the sample pushed this many calls ago.

    TruePeakDetector() {
        for (uint32_t phase = 0; phase < 3; ++phase) {
            const double offset = 0.25 * (phase + 1);
            double sum = 0.0;
            for (uint32_t t = 0; t < kTaps; ++t) {
                const double x = static_cast<double>(t) - (kTaps / 2.0 - 1.0) - offset;
                const double window = 0.5 + 0.5 * std::cos(2.0 * kPi * x / (kTaps + 1.0));
                const double value = std::sin(kPi * x) / (kPi * x) * window;
                coefficients_[phase][t] = static_cast<float>(value);
                sum += value;
            }
            for (float& c : coefficients_[phase]) c = static_cast<float>(c / sum);
        }
    }
    void reset() {
        for (float& h : history_) h = 0.0f;
        between_ = 0.0f;
        position_ = 0;
    }
    float process(float sample) {
        history_[position_] = history_[position_ + kTaps] = sample;
        position_ = (position_ + 1) % kTaps;
        const float* oldest = history_ + position_;
        float next = 0.0f;
        for (const auto& phase : coefficients_) {
            float sum = 0.0f;
            for (uint32_t t = 0; t < kTaps; ++t) sum += phase[t] * oldest[t];
            next = std::max(next, std::fabs(sum));
        }
        // oldest[kTaps/2 - 1] sits just before the peaks found now and just after the ones found last time.
        const float peak = std::max({std::fabs(oldest[kTaps / 2 - 1]), between_, next});
        between_ = next;
        return peak;
    }

private:
    float coefficients_[3][kTaps] = {};
    float history_[2 * kTaps] = {};
    float between_ = 0.0f;
    uint32_t position_ = 0;
};

}  // namespace bsp
