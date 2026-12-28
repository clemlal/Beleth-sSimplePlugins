// SPDX-License-Identifier: MIT
// Plays up to six notes for each key.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::chord {

namespace {

constexpr uint32_t kAdded = 5;
enum Id : uint32_t { kLevel = 1, kStrum, kDirection, kFirstNote = 10 };

class ChordProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

private:
    using Held = std::array<Pressed, kAdded + 1>;

    void keyDown(int channel, int key, int velocity) override {
        keyUp(channel, key);
        // Lowest note first, each pitch once.
        std::array<int, kAdded + 1> offsets{};
        size_t count = 1;
        for (uint32_t i = 0; i < kAdded; ++i) {
            const int offset = params_.geti(kFirstNote + i);
            if (std::find(offsets.begin(), offsets.begin() + count, offset) == offsets.begin() + count)
                offsets[count++] = offset;
        }
        std::sort(offsets.begin(), offsets.begin() + count);
        if (params_.on(kDirection)) std::reverse(offsets.begin(), offsets.begin() + count);

        const double gap = params_.get(kStrum) * 0.001 * sampleRate_;
        const double level = params_.get(kLevel) * 0.01;
        for (size_t i = 0; i < count; ++i) {
            const double force = offsets[i] == 0 ? velocity : velocity * level;
            held_.at(channel, key)[i] = press(channel, key + offsets[i], static_cast<int>(std::lround(force)),
                                              static_cast<int64_t>(gap * static_cast<double>(i)));
        }
    }
    void keyUp(int channel, int key) override {
        for (Pressed& note : held_.at(channel, key)) release(note);
    }
    void forget() override { held_.clear(); }

    PerKey<Held> held_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.chord";
        p.name = "Beleth Chord";
        p.description = "MIDI: plays a chord for every key, with an optional strum";
        p.noteEffect = true;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT};
        const int defaults[kAdded] = {4, 7, 0, 0, 0};
        for (uint32_t i = 0; i < kAdded; ++i) {
            const std::string number = std::to_string(i + 2);
            p.params.push_back(integer(kFirstNote + i, ("note" + number).c_str(), ("Note " + number).c_str(), -24, 24,
                                       defaults[i], Unit::Semitones));
        }
        p.params.push_back(percent(kLevel, "level", "Added force", 1.0, 100.0, 100.0));
        p.params.push_back(milliseconds(kStrum, "strum", "Strum", 0.0, 100.0, 0.0));
        p.params.push_back(choice(kDirection, "direction", "Strum from", {"Lowest", "Highest"}, 0));
        // Distances in semitones from the played key. Zero adds nothing.
        const auto notes = [](std::initializer_list<int> offsets) {
            std::vector<Setting> settings = {{"note2", 0}, {"note3", 0}};
            size_t i = 0;
            for (const int offset : offsets) {
                const Setting setting("note" + std::to_string(i + 2), offset);
                if (i < settings.size())
                    settings[i] = setting;
                else
                    settings.push_back(setting);
                ++i;
            }
            return settings;
        };
        std::vector<Setting> guitar = notes({7, 12, 16, 19, 24});
        guitar.insert(guitar.end(), {{"level", 85}, {"strum", 14}});
        p.presets = {
            {"Major", "Root, major third, fifth", notes({4, 7})},
            {"Minor", "Root, minor third, fifth", notes({3, 7})},
            {"Major seventh", "Calm and open: jazz, soul, lo-fi", notes({4, 7, 11})},
            {"Minor seventh", "Darker, the basis of house and funk", notes({3, 7, 10})},
            {"Dominant ninth", "Without the fifth, which is hardly missed", notes({4, 10, 14})},
            {"Power chord", "No third, so it stays clear with distortion", notes({7, 12})},
            {"Open major", "The third one octave up: wide, clear in low registers", notes({7, 16})},
            {"Octaves", "One line, three octaves", notes({-12, 12})},
            {"Guitar strum", "The six strings of an open E chord, 14 ms apart", guitar},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ChordProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<KeyboardGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::chord
