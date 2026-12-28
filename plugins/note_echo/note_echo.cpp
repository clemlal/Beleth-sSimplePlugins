// SPDX-License-Identifier: MIT
// Repeats notes instead of sound, so every repeat is a fresh note of the instrument.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::note_echo {

namespace {

enum Id : uint32_t { kMode = 1, kTime, kNote, kRepeats, kFade, kPitch, kOriginal };

class NoteEchoProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

private:
    // The repeats of a key are fixed when it goes down, whatever happens to the controls before it comes up.
    struct Held {
        Pressed original;
        int repeats = 0, pitch = 0;
        int64_t spacing = 0, time = 0;
    };

    int64_t spacing() const {
        const double seconds =
            params_.on(kMode) ? kNoteLengths[params_.geti(kNote)].beats * 60.0 / tempo_ : params_.get(kTime) * 0.001;
        return std::max<int64_t>(1, std::llround(seconds * sampleRate_));
    }

    void keyDown(int channel, int key, int velocity) override {
        keyUp(channel, key);
        Held& held = held_.at(channel, key);
        if (params_.on(kOriginal)) held.original = press(channel, key, velocity);
        held.pitch = params_.geti(kPitch);
        held.spacing = spacing();
        held.time = now();
        held.repeats = 0;
        double force = velocity;
        const int wanted = params_.geti(kRepeats);
        while (held.repeats < wanted) {
            force *= 1.0 - params_.get(kFade) * 0.01;
            const int out = static_cast<int>(std::lround(force)), next = held.repeats + 1;
            if (out < 1 || !press(channel, key + held.pitch * next, out, held.spacing * next).active) break;
            held.repeats = next;
        }
    }
    void keyUp(int channel, int key) override {
        Held& held = held_.at(channel, key);
        release(held.original);
        for (int i = 1; i <= held.repeats; ++i) {
            const int64_t later = held.spacing * i;
            Pressed repeat = {true, static_cast<uint8_t>(channel), static_cast<uint8_t>(key + held.pitch * i),
                              held.time + later};
            release(repeat, later);
        }
        held.repeats = 0;
    }
    void run(const AudioBlock& block) override { tempo_ = block.tempo; }
    void forget() override { held_.clear(); }

    PerKey<Held> held_;
    double tempo_ = 120.0;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.note-echo";
        p.name = "Beleth Note Echo";
        p.description = "MIDI: repeats notes, softer or higher each time";
        p.noteEffect = true;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, CLAP_PLUGIN_FEATURE_DELAY};
        p.params = {
            choice(kMode, "sync", "Time in", {"ms", "Notes"}, 1),
            milliseconds(kTime, "time", "Time", 10.0, 2000.0, 250.0),
            choice(kNote, "note", "Note length", noteLengthNames(), 5),
            integer(kRepeats, "repeats", "Repeats", 0, 16, 3),
            percent(kFade, "fade", "Softer by", 0.0, 90.0, 30.0),
            integer(kPitch, "pitch", "Higher by", -12, 12, 0, Unit::Semitones),
            toggle(kOriginal, "original", "Play original", true),
        };
        p.presets = {
            {"Dotted eighths", "Falls between the beats, so it adds movement", {{"note", "1/8 D"}, {"repeats", 4}}},
            {"Drum roll", "Four fast repeats at nearly full force", {{"note", "1/32"}, {"repeats", 4}, {"fade", 8}}},
            {"Climbing octaves",
             "Each repeat one octave higher",
             {{"note", "1/16"}, {"repeats", 3}, {"fade", 20}, {"pitch", 12}}},
            {"Falling fifths",
             "Stacked fifths, a wide and open harmony",
             {{"note", "1/8"}, {"repeats", 3}, {"fade", 25}, {"pitch", -7}}},
            {"Flam", "One softer hit 25 ms later, as drummers do", {{"sync", "ms"}, {"time", 25}, {"repeats", 1}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<NoteEchoProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<KeyboardGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::note_echo
