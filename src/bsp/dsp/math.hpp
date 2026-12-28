// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bsp {

constexpr double kPi = 3.14159265358979323846;

inline float dbToGain(float db) { return std::exp(db * 0.11512925464970228f); }
inline float gainToDb(float gain) { return 8.685889638065037f * std::log(std::max(gain, 1e-9f)); }

inline uint32_t msToSamples(double ms, double sampleRate) {
    return static_cast<uint32_t>(std::lround(ms * 0.001 * sampleRate));
}

// Per-sample coefficient of a one-pole smoother that covers 63% of a step in the given time.
inline float smoothingCoefficient(double ms, double sampleRate) {
    return ms <= 0.0 ? 1.0f : static_cast<float>(1.0 - std::exp(-1.0 / (ms * 0.001 * sampleRate)));
}

// Removes zipper noise from gain-like controls.
class Smoothed {
public:
    void prepare(double sampleRate, double ms = 10.0) { coefficient_ = smoothingCoefficient(ms, sampleRate); }
    void setTarget(float target) { target_ = target; }
    void snap() { value_ = target_; }
    float next() {
        value_ += coefficient_ * (target_ - value_);
        return value_;
    }
    float value() const { return value_; }

private:
    float value_ = 0.0f, target_ = 0.0f, coefficient_ = 1.0f;
};

// Peak level with a fast attack and a readable fall, for on-screen meters.
class PeakMeter {
public:
    void prepare(double sampleRate) { sampleRate_ = sampleRate; }
    void reset() { value_ = 0.0f; }
    float process(const float* samples, uint32_t count) {
        float peak = 0.0f;
        for (uint32_t i = 0; i < count; ++i) peak = std::max(peak, std::fabs(samples[i]));
        const float fall = std::exp(-static_cast<float>(count / sampleRate_) * 4.0f);
        value_ = std::max(peak, value_ * fall);
        return value_;
    }

private:
    double sampleRate_ = 48000.0;
    float value_ = 0.0f;
};

}  // namespace bsp
