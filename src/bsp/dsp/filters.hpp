// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <complex>

#include "bsp/dsp/math.hpp"

namespace bsp {

enum class FilterType { LowPass, HighPass, BandPass, Notch, AllPass, Bell, LowShelf, HighShelf };

constexpr double kButterworthQ = 0.70710678118654752;

// Second-order trapezoidal state variable filter. It stays stable and quiet while its settings move, unlike direct
// form biquads. Method: Andrew Simper, "Solving the continuous SVF equations using trapezoidal integration", 2013.
struct SvfCoefficients {
    double g = 0, k = 1, a1 = 1, a2 = 0, a3 = 0, m0 = 1, m1 = 0, m2 = 0;

    static SvfCoefficients make(FilterType type, double frequency, double q, double gainDb, double sampleRate) {
        SvfCoefficients c;
        const double w = std::tan(kPi * std::clamp(frequency, 1.0, sampleRate * 0.49) / sampleRate);
        const double a = std::pow(10.0, gainDb / 40.0);
        c.g = w;
        c.k = 1.0 / q;
        switch (type) {
            case FilterType::LowPass: c.mix(0, 0, 1); break;
            case FilterType::HighPass: c.mix(1, -c.k, -1); break;
            case FilterType::BandPass: c.mix(0, c.k, 0); break;
            case FilterType::Notch: c.mix(1, -c.k, 0); break;
            case FilterType::AllPass: c.mix(1, -2.0 * c.k, 0); break;
            case FilterType::Bell:
                c.k = 1.0 / (q * a);
                c.mix(1, c.k * (a * a - 1.0), 0);
                break;
            case FilterType::LowShelf:
                c.g = w / std::sqrt(a);
                c.mix(1, c.k * (a - 1.0), a * a - 1.0);
                break;
            case FilterType::HighShelf:
                c.g = w * std::sqrt(a);
                c.mix(a * a, c.k * (1.0 - a) * a, 1.0 - a * a);
                break;
        }
        c.a1 = 1.0 / (1.0 + c.g * (c.g + c.k));
        c.a2 = c.g * c.a1;
        c.a3 = c.g * c.a2;
        return c;
    }

    double magnitude(double frequency, double sampleRate) const {
        const std::complex<double> s(0.0, std::tan(kPi * std::min(frequency, sampleRate * 0.4999) / sampleRate) / g);
        const std::complex<double> d = s * s + k * s + 1.0;
        return std::abs(m0 + m1 * s / d + m2 / d);
    }

private:
    void mix(double x, double y, double z) {
        m0 = x;
        m1 = y;
        m2 = z;
    }
};

class Svf {
public:
    void reset() { s1_ = s2_ = 0.0; }
    float process(const SvfCoefficients& c, float input) {
        const double x = input;
        const double v3 = x - s2_;
        const double v1 = c.a1 * s1_ + c.a2 * v3;
        const double v2 = s2_ + c.a2 * s1_ + c.a3 * v3;
        s1_ = 2.0 * v1 - s1_;
        s2_ = 2.0 * v2 - s2_;
        return static_cast<float>(c.m0 * x + c.m1 * v1 + c.m2 * v2);
    }

private:
    double s1_ = 0.0, s2_ = 0.0;
};

// Low cut followed by high cut on a stereo signal. Each one switches off at the end of its range.
class BandLimiter {
public:
    static constexpr double kLowOff = 20.0, kHighOff = 20000.0;

    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        low_ = high_ = -1.0;
        reset();
    }
    void reset() {
        for (Svf& f : filters_) f.reset();
    }
    void set(double lowCut, double highCut) {
        if (lowCut != low_)
            lowCoefficients_ = SvfCoefficients::make(FilterType::HighPass, lowCut, kButterworthQ, 0, sampleRate_);
        if (highCut != high_)
            highCoefficients_ = SvfCoefficients::make(FilterType::LowPass, highCut, kButterworthQ, 0, sampleRate_);
        low_ = lowCut;
        high_ = highCut;
    }
    void process(float& left, float& right) {
        if (low_ > kLowOff) {
            left = filters_[0].process(lowCoefficients_, left);
            right = filters_[1].process(lowCoefficients_, right);
        }
        if (high_ < kHighOff) {
            left = filters_[2].process(highCoefficients_, left);
            right = filters_[3].process(highCoefficients_, right);
        }
    }

private:
    double sampleRate_ = 48000.0, low_ = -1.0, high_ = -1.0;
    SvfCoefficients lowCoefficients_, highCoefficients_;
    std::array<Svf, 4> filters_;
};

}  // namespace bsp
