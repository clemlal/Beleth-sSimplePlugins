// SPDX-License-Identifier: MIT
// Attack, decay, sustain, release.
#pragma once

#include "bsp/dsp/math.hpp"

namespace bsp {

struct EnvelopeShape {
    float attack = 1.0f, decay = 1.0f, sustain = 1.0f, release = 1.0f, cut = 1.0f;

    static EnvelopeShape make(double attackMs, double decayMs, float sustain, double releaseMs, double sampleRate) {
        EnvelopeShape s;
        s.attack = static_cast<float>(1.0 / std::max(1.0, attackMs * 0.001 * sampleRate));
        // Exponential stages reach about 1% in the time shown.
        s.decay = smoothingCoefficient(decayMs / 4.6, sampleRate);
        s.sustain = sustain;
        s.release = smoothingCoefficient(releaseMs / 4.6, sampleRate);
        s.cut = static_cast<float>(1.0 / (0.005 * sampleRate));
        return s;
    }
};

class Envelope {
public:
    enum class Stage { Off, Attack, Decay, Release, Cut };

    // Starts from the current level, so retriggering does not click.
    void start() { stage_ = Stage::Attack; }
    void release() {
        if (stage_ != Stage::Off && stage_ != Stage::Cut) stage_ = Stage::Release;
    }
    // Ends in 5 ms, to make room for another voice.
    void cut() {
        if (stage_ != Stage::Off) stage_ = Stage::Cut;
    }
    void reset() {
        stage_ = Stage::Off;
        level_ = 0.0f;
    }
    Stage stage() const { return stage_; }
    bool active() const { return stage_ != Stage::Off; }
    float level() const { return level_; }

    float next(const EnvelopeShape& shape) {
        switch (stage_) {
            case Stage::Attack:
                level_ += shape.attack;
                if (level_ >= 1.0f) {
                    level_ = 1.0f;
                    stage_ = Stage::Decay;
                }
                break;
            case Stage::Decay: level_ += shape.decay * (shape.sustain - level_); break;
            case Stage::Release:
                level_ -= shape.release * level_;
                if (level_ < 1e-4f) reset();
                break;
            case Stage::Cut:
                level_ -= shape.cut;
                if (level_ <= 0.0f) reset();
                break;
            case Stage::Off: break;
        }
        return level_;
    }

private:
    Stage stage_ = Stage::Off;
    float level_ = 0.0f;
};

}  // namespace bsp
