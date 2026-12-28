// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace bsp {

struct ScaleShape {
    const char* name;
    uint16_t keys;  // Bit n is set when the note n semitones above the root belongs to the scale.
};
constexpr uint16_t scaleKeys(std::initializer_list<int> semitones) {
    uint16_t bits = 0;
    for (const int s : semitones) bits = static_cast<uint16_t>(bits | (1 << s));
    return bits;
}
inline constexpr ScaleShape kScales[] = {{"All notes", 0xFFF},
                                         {"Major", scaleKeys({0, 2, 4, 5, 7, 9, 11})},
                                         {"Minor", scaleKeys({0, 2, 3, 5, 7, 8, 10})},
                                         {"Harmonic minor", scaleKeys({0, 2, 3, 5, 7, 8, 11})},
                                         {"Melodic minor", scaleKeys({0, 2, 3, 5, 7, 9, 11})},
                                         {"Dorian", scaleKeys({0, 2, 3, 5, 7, 9, 10})},
                                         {"Phrygian", scaleKeys({0, 1, 3, 5, 7, 8, 10})},
                                         {"Lydian", scaleKeys({0, 2, 4, 6, 7, 9, 11})},
                                         {"Mixolydian", scaleKeys({0, 2, 4, 5, 7, 9, 10})},
                                         {"Major pentatonic", scaleKeys({0, 2, 4, 7, 9})},
                                         {"Minor pentatonic", scaleKeys({0, 3, 5, 7, 10})},
                                         {"Blues", scaleKeys({0, 3, 5, 6, 7, 10})},
                                         {"Whole tone", scaleKeys({0, 2, 4, 6, 8, 10})}};

// Sessions store positions in this list: only ever add at the end.
inline std::vector<std::string> scaleNames() {
    std::vector<std::string> names;
    for (const ScaleShape& s : kScales) names.push_back(s.name);
    return names;
}
inline std::vector<std::string> pitchClassNames() {
    return {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
}
inline bool inScale(uint16_t scale, int root, int key) { return ((scale >> ((key - root + 120) % 12)) & 1) != 0; }

}  // namespace bsp
