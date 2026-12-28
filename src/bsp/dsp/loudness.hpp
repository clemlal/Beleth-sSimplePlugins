// SPDX-License-Identifier: MIT
// Loudness as defined by ITU-R BS.1770-4, EBU Tech 3341 (meters) and EBU Tech 3342 (loudness range).
#pragma once

#include <array>
#include <cmath>
#include <complex>

#include "bsp/dsp/math.hpp"

namespace bsp {

// The two filters of BS.1770, which are only given for 48 kHz. Their analogue form comes from B. De Man, "Evaluation
// of Implementations of the EBU R128 Loudness Measurement", AES 145th Convention, 2018.
class KWeighting {
public:
    void prepare(double sampleRate) {
        {
            const double k = std::tan(kPi * 1681.9744509555319 / sampleRate), q = 0.7071752369554196;
            const double high = std::pow(10.0, 3.999843853973347 / 20.0), band = std::pow(high, 0.4996667741545416);
            const double a0 = 1.0 + k / q + k * k;
            shelf_ = {(high + band * k / q + k * k) / a0, 2.0 * (k * k - high) / a0, (high - band * k / q + k * k) / a0,
                      2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
        }
        {
            const double k = std::tan(kPi * 38.13547087602444 / sampleRate), q = 0.5003270373238773;
            const double a0 = 1.0 + k / q + k * k;
            highPass_ = {1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
        }
        reset();
    }
    void reset() { first_ = second_ = State(); }
    double process(double x) { return run(highPass_, second_, run(shelf_, first_, x)); }

private:
    struct Coefficients {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    };
    struct State {
        double s1 = 0, s2 = 0;
    };
    static double run(const Coefficients& c, State& s, double x) {
        const double y = c.b0 * x + s.s1;
        s.s1 = c.b1 * x - c.a1 * y + s.s2;
        s.s2 = c.b2 * x - c.a2 * y;
        return y;
    }
    Coefficients shelf_, highPass_;
    State first_, second_;
};

inline double loudnessOf(double meanSquare) { return -0.691 + 10.0 * std::log10(std::max(meanSquare, 1e-12)); }

// Counts how often each loudness occurs, so a song of any length needs no more memory than a short one.
class LoudnessHistogram {
public:
    void reset() { bins_.fill(Bin()); }
    void add(double meanSquare) {
        const double loudness = loudnessOf(meanSquare);
        if (loudness < kLowest) return;  // The absolute gate.
        Bin& bin = bins_[index(loudness)];
        ++bin.count;
        bin.energy += meanSquare;
    }
    // Mean energy of everything at or above a loudness, or 0 when there is nothing.
    double meanAbove(double loudness) const {
        double energy = 0.0;
        uint64_t count = 0;
        for (size_t i = index(loudness); i < bins_.size(); ++i) {
            energy += bins_[i].energy;
            count += bins_[i].count;
        }
        return count == 0 ? 0.0 : energy / static_cast<double>(count);
    }
    // The loudness that a share of everything above `from` stays below.
    double percentile(double share, double from) const {
        uint64_t count = 0;
        for (size_t i = index(from); i < bins_.size(); ++i) count += bins_[i].count;
        const double wanted = share * static_cast<double>(count);
        double passed = 0.0;
        for (size_t i = index(from); i < bins_.size(); ++i) {
            passed += static_cast<double>(bins_[i].count);
            if (passed >= wanted && bins_[i].count > 0) return kLowest + (static_cast<double>(i) + 0.5) * kWidth;
        }
        return kLowest;
    }

private:
    static constexpr double kLowest = -70.0, kWidth = 0.1;
    struct Bin {
        double energy = 0.0;
        uint64_t count = 0;
    };
    std::array<Bin, 800> bins_{};

    size_t index(double loudness) const {
        const double at = (loudness - kLowest) / kWidth;
        return static_cast<size_t>(std::clamp(at, 0.0, static_cast<double>(bins_.size() - 1)));
    }
};

class LoudnessMeter {
public:
    static constexpr float kSilence = -120.0f;

    void prepare(double sampleRate) {
        for (KWeighting& w : weighting_) w.prepare(sampleRate);
        hop_ = static_cast<uint32_t>(std::lround(0.1 * sampleRate));
        reset();
    }
    // Forgets everything.
    void reset() {
        for (KWeighting& w : weighting_) w.reset();
        recent_.fill(0.0);
        hopCount_ = 0;
        restart();
    }
    // Starts the measurement of the whole song again.
    void restart() {
        blocks_.reset();
        shortBlocks_.reset();
        integrated_ = loudestMomentary_ = kSilence;
        range_ = 0.0f;
        filled_ = 0;
        energy_ = 0.0;
        samples_ = 0;
    }
    void process(float left, float right) {
        const double l = weighting_[0].process(static_cast<double>(left));
        const double r = weighting_[1].process(static_cast<double>(right));
        energy_ += l * l + r * r;
        if (++samples_ == hop_) finishHop();
    }

    float momentary() const { return momentary_; }    // Last 400 ms.
    float shortTerm() const { return shortTerm_; }    // Last 3 s.
    float integrated() const { return integrated_; }  // Since restart(), without the pauses.
    float range() const { return range_; }
    float loudestMomentary() const { return loudestMomentary_; }
    double seconds() const { return 0.1 * filled_; }

private:
    double meanOfLast(uint32_t hops) const {
        double sum = 0.0;
        for (uint32_t i = 0; i < hops; ++i) sum += recent_[(hopCount_ - 1 - i) % recent_.size()];
        return sum / hops;
    }
    static float shown(double meanSquare) {
        return meanSquare <= 1e-12 ? kSilence : static_cast<float>(loudnessOf(meanSquare));
    }
    void finishHop() {
        recent_[hopCount_++ % recent_.size()] = energy_ / hop_;
        energy_ = 0.0;
        samples_ = 0;
        ++filled_;
        const double momentary = meanOfLast(4), shortTerm = meanOfLast(30);
        momentary_ = shown(momentary);
        shortTerm_ = shown(shortTerm);
        if (filled_ >= 4) {
            blocks_.add(momentary);
            loudestMomentary_ = std::max(loudestMomentary_, momentary_);
            const double ungated = blocks_.meanAbove(-70.0);
            if (ungated > 0.0) integrated_ = shown(blocks_.meanAbove(loudnessOf(ungated) - 10.0));
        }
        if (filled_ >= 30) {
            shortBlocks_.add(shortTerm);
            const double ungated = shortBlocks_.meanAbove(-70.0);
            if (ungated > 0.0) {
                const double gate = loudnessOf(ungated) - 20.0;
                range_ = static_cast<float>(shortBlocks_.percentile(0.95, gate) - shortBlocks_.percentile(0.10, gate));
            }
        }
    }

    KWeighting weighting_[2];
    LoudnessHistogram blocks_, shortBlocks_;
    std::array<double, 30> recent_{};  // Energy of the last 3 s in steps of 100 ms.
    uint32_t hop_ = 4800, samples_ = 0, filled_ = 0;
    uint32_t hopCount_ = 0;
    double energy_ = 0.0;
    float momentary_ = kSilence, shortTerm_ = kSilence, integrated_ = kSilence, loudestMomentary_ = kSilence;
    float range_ = 0.0f;
};

}  // namespace bsp
