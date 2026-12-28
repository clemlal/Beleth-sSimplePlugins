// SPDX-License-Identifier: MIT
// Runs a stretch of processing at four times the sample rate, so the harmonics made by distortion do not fold back.
// Half-band filters made of two all-pass chains, which delay the sound by a few samples only. Design: R. A. Valenzuela
// and A. G. Constantinides, "Digital Signal Processing Schemes for Efficient Interpolation and Decimation",
// IEE Proceedings G 130(6), 1983.
#pragma once

#include <array>

#include "bsp/dsp/math.hpp"

namespace bsp {

// Coefficients of an elliptic half-band filter. `transition` is the width of its slope as a share of its sample rate.
template <int kCount>
std::array<double, kCount> halfBandCoefficients(double transition) {
    double k = std::tan((1.0 - 2.0 * transition) * kPi / 4.0);
    k *= k;
    const double root = std::pow(1.0 - k * k, 0.25);
    const double e = 0.5 * (1.0 - root) / (1.0 + root), e4 = e * e * e * e;
    const double q = e * (1.0 + e4 * (2.0 + e4 * (15.0 + 150.0 * e4)));
    const int order = 2 * kCount + 1;
    std::array<double, kCount> result{};
    for (int c = 1; c <= kCount; ++c) {
        double above = 0.0, below = 0.5;
        for (int i = 0; i < 12; ++i)
            above += std::pow(q, i * (i + 1)) * std::sin((2 * i + 1) * c * kPi / order) * (i % 2 ? -1 : 1);
        for (int i = 1; i < 12; ++i) below += std::pow(q, i * i) * std::cos(2 * i * c * kPi / order) * (i % 2 ? -1 : 1);
        const double ratio = above * std::pow(q, 0.25) / below, w = ratio * ratio;
        const double x = std::sqrt((1.0 - w * k) * (1.0 - w / k)) / (1.0 + w);
        result[static_cast<size_t>(c - 1)] = (1.0 - x) / (1.0 + x);
    }
    return result;
}

template <int kCount>
class HalfBand {
public:
    explicit HalfBand(double transition) : coefficients_(halfBandCoefficients<kCount>(transition)) {}
    void reset() { up_ = down_ = State(); }

    void up(double in, double& first, double& second) {
        first = run(up_, 0, in);
        second = run(up_, 1, in);
    }
    double down(double first, double second) { return 0.5 * (run(down_, 1, first) + run(down_, 0, second)); }

private:
    struct State {
        std::array<double, kCount> in{}, out{};
    };
    // The even coefficients form one chain and the odd ones the other.
    double run(State& s, size_t chain, double x) const {
        for (size_t i = chain; i < kCount; i += 2) {
            const double y = coefficients_[i] * (x - s.out[i]) + s.in[i];
            s.in[i] = x;
            s.out[i] = y;
            x = y;
        }
        return x;
    }
    std::array<double, kCount> coefficients_;
    State up_, down_;
};

class Oversampler {
public:
    static constexpr int kFactor = 4;
    static constexpr uint32_t kLatency = 5;  // Measured below 5 kHz, rounded.

    void reset() {
        outer_.reset();
        inner_.reset();
    }
    // Calls shape(sample) four times.
    template <typename Function>
    float process(float in, Function shape) {
        double a = 0.0, b = 0.0, half[2] = {};
        outer_.up(static_cast<double>(in), half[0], half[1]);
        for (double& h : half) {
            inner_.up(h, a, b);
            a = shape(a);
            b = shape(b);
            h = inner_.down(a, b);
        }
        return static_cast<float>(outer_.down(half[0], half[1]));
    }

private:
    HalfBand<10> outer_{0.02};
    HalfBand<6> inner_{0.12};
};

}  // namespace bsp
