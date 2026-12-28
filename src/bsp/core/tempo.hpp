// SPDX-License-Identifier: MIT
// Note lengths and musical grids.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "bsp/core/plugin.hpp"

namespace bsp {

// Note lengths offered by everything that follows the tempo.
struct NoteLength {
    const char* name;
    double beats;
};
inline constexpr NoteLength kNoteLengths[] = {
    {"1/32", 0.125},      {"1/16 T", 1.0 / 6.0}, {"1/16", 0.25},       {"1/16 D", 0.375}, {"1/8 T", 1.0 / 3.0},
    {"1/8", 0.5},         {"1/8 D", 0.75},       {"1/4 T", 2.0 / 3.0}, {"1/4", 1.0},      {"1/4 D", 1.5},
    {"1/2 T", 4.0 / 3.0}, {"1/2", 2.0},          {"1/2 D", 3.0},       {"1 bar", 4.0}};
inline std::vector<std::string> noteLengthNames() {
    std::vector<std::string> names;
    for (const NoteLength& n : kNoteLengths) names.push_back(n.name);
    return names;
}

// Finds where the steps of a musical grid fall inside each block. Follows the song when it plays, and otherwise counts
// from the moment it was restarted.
class StepClock {
public:
    void restart() {
        beat_ = 0.0;
        next_ = 0;
        following_ = false;
    }

    // Swing is the share of a pair of steps taken by the first one: 0.5 is straight, 2/3 is a triplet feel.
    // onStep(index, frame, samples until the following step)
    template <typename Function>
    void run(const AudioBlock& block, double sampleRate, double stepBeats, double swing, bool followSong,
             Function onStep) {
        const double perFrame = block.tempo / 60.0 / sampleRate;
        const bool follow = followSong && block.playing;
        // Hosts round the song position a little. Only a real jump moves the clock.
        if (follow && (!following_ || std::fabs(block.beat - beat_) > 0.01)) {
            beat_ = block.beat;
            next_ = firstFrom(beat_ - 1e-6, stepBeats, swing);
        } else if (stepBeats != stepBeats_ || swing != swing_) {
            next_ = firstFrom(beat_ - 1e-6, stepBeats, swing);
        } else if (follow) {
            beat_ = block.beat;
        }
        following_ = follow;
        stepBeats_ = stepBeats;
        swing_ = swing;

        const double end = beat_ + block.frames * perFrame;
        for (;; ++next_) {
            const double start = onset(next_, stepBeats, swing);
            const double frame = std::max(0.0, std::ceil((start - beat_) / perFrame - 1e-3));
            if (frame >= block.frames) break;
            onStep(next_, static_cast<uint32_t>(frame), (onset(next_ + 1, stepBeats, swing) - start) / perFrame);
        }
        beat_ = end;
    }

private:
    static double onset(int64_t index, double stepBeats, double swing) {
        const int64_t pair = index >= 0 ? index / 2 : (index - 1) / 2;
        return 2.0 * stepBeats * (static_cast<double>(pair) + (index - 2 * pair == 0 ? 0.0 : swing));
    }
    static int64_t firstFrom(double beat, double stepBeats, double swing) {
        auto index = static_cast<int64_t>(std::floor(beat / stepBeats)) - 1;
        while (onset(index, stepBeats, swing) < beat) ++index;
        return index;
    }

    double beat_ = 0.0, stepBeats_ = 0.0, swing_ = 0.0;
    int64_t next_ = 0;
    bool following_ = false;
};

}  // namespace bsp
