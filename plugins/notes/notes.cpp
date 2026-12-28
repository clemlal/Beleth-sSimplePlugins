// SPDX-License-Identifier: MIT
// Moves notes: transpose, key range, scale and channel.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::notes {

namespace {

enum Id : uint32_t { kOctave = 1, kTranspose, kRoot, kScale, kOutside, kLowest, kHighest, kFrom, kTo };
enum Outside { Nearest, Down, Up, Skip };

struct ScaleShape {
    const char* name;
    uint16_t keys;  // Bit n is set when the note n semitones above the root belongs to the scale.
};
constexpr uint16_t keys(std::initializer_list<int> semitones) {
    uint16_t bits = 0;
    for (const int s : semitones) bits = static_cast<uint16_t>(bits | (1 << s));
    return bits;
}
constexpr ScaleShape kScales[] = {{"All notes", 0xFFF},
                                  {"Major", keys({0, 2, 4, 5, 7, 9, 11})},
                                  {"Minor", keys({0, 2, 3, 5, 7, 8, 10})},
                                  {"Harmonic minor", keys({0, 2, 3, 5, 7, 8, 11})},
                                  {"Melodic minor", keys({0, 2, 3, 5, 7, 9, 11})},
                                  {"Dorian", keys({0, 2, 3, 5, 7, 9, 10})},
                                  {"Phrygian", keys({0, 1, 3, 5, 7, 8, 10})},
                                  {"Lydian", keys({0, 2, 4, 6, 7, 9, 11})},
                                  {"Mixolydian", keys({0, 2, 4, 5, 7, 9, 10})},
                                  {"Major pentatonic", keys({0, 2, 4, 7, 9})},
                                  {"Minor pentatonic", keys({0, 3, 5, 7, 10})},
                                  {"Blues", keys({0, 3, 5, 6, 7, 10})},
                                  {"Whole tone", keys({0, 2, 4, 6, 8, 10})}};

// The closest key of the scale in the wanted direction, or -1 to leave the note out.
int fit(int key, int root, uint16_t scale, int outside) {
    const auto belongs = [&](int k) { return ((scale >> ((k - root + 120) % 12)) & 1) != 0; };
    if (belongs(key)) return key;
    if (outside == Skip) return -1;
    for (int distance = 1; distance < 12; ++distance) {
        if (outside != Up && belongs(key - distance)) return key - distance;
        if (outside != Down && belongs(key + distance)) return key + distance;
    }
    return -1;
}

class NotesProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

private:
    bool accepts(int channel) const {
        const int from = params_.geti(kFrom);
        return from == 0 || from == channel + 1;
    }
    int target(int channel) const {
        const int to = params_.geti(kTo);
        return to == 0 ? channel : to - 1;
    }

    void keyDown(int channel, int key, int velocity) override {
        release(held_.at(channel, key));
        if (!accepts(channel) || key < params_.geti(kLowest) || key > params_.geti(kHighest)) return;
        const int moved = key + 12 * params_.geti(kOctave) + params_.geti(kTranspose);
        const int fitted = fit(moved, params_.geti(kRoot), kScales[params_.geti(kScale)].keys, params_.geti(kOutside));
        held_.at(channel, key) = press(target(channel), fitted, velocity);
    }
    void keyUp(int channel, int key) override { release(held_.at(channel, key)); }
    void other(const MidiMessage& m) override {
        if (m.kind() == 0xF0) return send(m);
        if (accepts(m.channel())) send(MidiMessage::make(m.kind(), target(m.channel()), m.data1, m.data2));
    }
    void forget() override { held_.clear(); }

    PerKey<Pressed> held_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.notes";
        p.name = "Beleth Notes";
        p.description = "MIDI: transpose, scale, key range and channel";
        p.noteEffect = true;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY};
        std::vector<std::string> scales, from = {"All"}, to = {"Same"};
        for (const ScaleShape& s : kScales) scales.push_back(s.name);
        for (int channel = 1; channel <= 16; ++channel) {
            from.push_back(std::to_string(channel));
            to.push_back(std::to_string(channel));
        }
        p.params = {
            integer(kOctave, "octave", "Octave", -4, 4, 0),
            integer(kTranspose, "transpose", "Transpose", -12, 12, 0, Unit::Semitones),
            choice(kScale, "scale", "Scale", scales, 0),
            choice(kRoot, "root", "Root", {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}, 0),
            choice(kOutside, "outside", "Other notes", {"Nearest", "Down", "Up", "Skip"}, Nearest),
            keyNumber(kLowest, "lowest", "Lowest key", 0),
            keyNumber(kHighest, "highest", "Highest key", 127),
            choice(kFrom, "from_channel", "From channel", from, 0),
            choice(kTo, "to_channel", "To channel", to, 0),
        };
        p.presets = {
            {"Octave down", "Bass lines from a small keyboard", {{"octave", -1}}},
            {"Stay in C minor", "Wrong keys move to the nearest right one", {{"scale", "Minor"}}},
            {"No wrong notes",
             "Five notes that fit over almost any chord of the key",
             {{"scale", "Minor pentatonic"}, {"root", "A"}}},
            {"Chords in key",
             "After Beleth Chord on \"Major\": every chord fits the scale",
             {{"scale", "Major"}, {"outside", "Down"}}},
            {"Left hand", "Keyboard split: only keys below middle C", {{"highest", "B3"}}},
            {"Right hand", "Keyboard split: only middle C and above", {{"lowest", "C4"}}},
            {"Drums on channel 10", "Where General MIDI instruments expect them", {{"to_channel", "10"}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<NotesProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<KeyboardGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::notes
