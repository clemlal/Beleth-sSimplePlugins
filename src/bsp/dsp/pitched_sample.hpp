// SPDX-License-Identifier: MIT
// A recording that can be played at any speed. Lowers the cutoff when playing faster, and reads from halved copies
// beyond twice the speed.
#pragma once

#include <vector>

#include "bsp/dsp/audio_file.hpp"
#include "bsp/dsp/sinc.hpp"

namespace bsp {

class PitchedSample {
public:
    // Not for the audio thread.
    explicit PitchedSample(const AudioData& audio) : frames_(audio.frames()), sampleRate_(audio.sampleRate) {
        if (frames_ == 0) return;
        Level first;
        for (size_t c = 0; c < std::min<size_t>(2, audio.channels.size()); ++c) {
            std::vector<float> padded(frames_ + 2 * kPadding, 0.0f);
            std::copy(audio.channels[c].begin(), audio.channels[c].end(), padded.begin() + kPadding);
            first.push_back(std::move(padded));
        }
        levels_.push_back(std::move(first));
        while (levels_.size() < kMaxLevels && levels_.back()[0].size() > 2 * kPadding + 256)
            levels_.push_back(halved(levels_.back()));
    }

    size_t frames() const { return frames_; }
    double sampleRate() const { return sampleRate_; }

    // How to read when moving on by `step` source frames per output sample.
    struct Speed {
        size_t level = 0, cutoff = 0;
        double scale = 1.0;
    };
    Speed speed(double step) const {
        Speed s;
        while (step > 2.0 && s.level + 1 < levels_.size()) {
            ++s.level;
            step *= 0.5;
            s.scale *= 0.5;
        }
        s.cutoff = SincReader::cutoffFor(step);
        return s;
    }

    // Silent outside the recording.
    void read(double position, const Speed& speed, float& left, float& right) const {
        left = right = 0.0f;
        if (levels_.empty()) return;
        const Level& level = levels_[speed.level];
        const double at = position * speed.scale + static_cast<double>(kPadding);
        constexpr size_t kTaps = SincReader::kTaps;
        if (!(at >= kTaps) || at >= static_cast<double>(level[0].size() - kTaps)) return;
        const auto whole = static_cast<size_t>(at);
        const size_t first = whole + 1 - SincReader::kBefore;
        reader_.read(speed.cutoff, at - static_cast<double>(whole), level[0].data() + first,
                     level.back().data() + first, left, right);
    }

private:
    static constexpr size_t kPadding = 64, kMaxLevels = 12;
    using Level = std::vector<std::vector<float>>;  // One or two channels, silence at both ends.

    static Level halved(const Level& source) {
        constexpr int kHalf = 32;
        const LowPassKernel kernel(kHalf, 7.9);
        std::array<double, 2 * kHalf + 1> weights;
        double sum = 0.0;
        for (int n = -kHalf; n <= kHalf; ++n) sum += weights[static_cast<size_t>(n + kHalf)] = kernel(n, 0.25);
        Level result;
        for (const std::vector<float>& in : source) {
            const auto frames = static_cast<std::ptrdiff_t>(in.size() - 2 * kPadding);
            std::vector<float> out(static_cast<size_t>((frames + 1) / 2) + 2 * kPadding, 0.0f);
            for (std::ptrdiff_t i = 0; i < (frames + 1) / 2; ++i) {
                double value = 0.0;
                for (int n = -kHalf; n <= kHalf; ++n)
                    value += weights[static_cast<size_t>(n + kHalf)] *
                             static_cast<double>(in[static_cast<size_t>(2 * i + n + static_cast<int>(kPadding))]);
                out[static_cast<size_t>(i) + kPadding] = static_cast<float>(value / sum);
            }
            result.push_back(std::move(out));
        }
        return result;
    }

    size_t frames_;
    double sampleRate_;
    std::vector<Level> levels_;
    const SincReader& reader_ = SincReader::get();
};

}  // namespace bsp
