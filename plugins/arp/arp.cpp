// SPDX-License-Identifier: MIT
// Plays held chords one note at a time.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::arp {

namespace {

enum Id : uint32_t { kPattern = 1, kRate, kOctaves, kLength, kSwing, kHold, kStart };
enum Pattern { Up, Down, UpDown, AsPlayed, Random, Chord };

class ArpProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

private:
    struct Key {
        int channel, key, velocity;
        bool down;  // False when only the hold function keeps it.
    };

    void keyDown(int channel, int key, int velocity) override {
        const bool newChord = std::none_of(keys_.begin(), keys_.begin() + count_, [](const Key& k) { return k.down; });
        if (newChord) {
            count_ = 0;
            position_ = 0;
            clock_.restart();
        }
        remove(channel, key);
        if (count_ < keys_.size()) keys_[count_++] = {channel, key, velocity, true};
    }
    void keyUp(int channel, int key) override {
        for (size_t i = 0; i < count_; ++i)
            if (keys_[i].channel == channel && keys_[i].key == key) keys_[i].down = false;
        dropReleased();
    }
    void forget() override { count_ = 0; }

    void remove(int channel, int key) {
        const auto end = keys_.begin() + count_;
        count_ = static_cast<size_t>(
            std::remove_if(keys_.begin(), end, [&](const Key& k) { return k.channel == channel && k.key == key; }) -
            keys_.begin());
    }
    void dropReleased() {
        if (params_.on(kHold) || count_ == 0) return;
        const auto end = keys_.begin() + count_;
        count_ = static_cast<size_t>(std::remove_if(keys_.begin(), end, [](const Key& k) { return !k.down; }) -
                                     keys_.begin());
        if (count_ == 0) endNotes();
    }

    void run(const AudioBlock& block) override {
        dropReleased();
        if (count_ == 0) return;
        const double beats = kNoteLengths[params_.geti(kRate)].beats, swing = params_.get(kSwing) * 0.01;
        clock_.run(block, sampleRate_, beats, swing, !params_.on(kStart),
                   [this](int64_t, uint32_t frame, double length) { step(frame, length); });
    }

    void step(uint32_t frame, double stepLength) {
        const int pattern = params_.geti(kPattern);
        const auto length = static_cast<int64_t>(stepLength * params_.get(kLength) * 0.01);
        std::array<Key, kMaxKeys> order = keys_;
        if (pattern != AsPlayed)
            std::sort(order.begin(), order.begin() + count_, [](const Key& a, const Key& b) { return a.key < b.key; });
        const auto playNote = [&](const Key& k, int octave) {
            play(k.channel, k.key + 12 * octave, k.velocity, frame, length);
        };
        if (pattern == Chord) {
            const auto octave = static_cast<int>(position_++ % static_cast<uint32_t>(params_.geti(kOctaves)));
            for (size_t i = 0; i < count_; ++i) playNote(order[i], octave);
            return;
        }
        const auto total = static_cast<uint32_t>(count_) * static_cast<uint32_t>(params_.geti(kOctaves));
        uint32_t at = position_++ % total;
        if (pattern == Down) at = total - 1 - at;
        if (pattern == Random) at = std::min(total - 1, static_cast<uint32_t>(random() * total));
        if (pattern == UpDown && total > 1) {
            // The top and bottom notes are played once per round, not twice.
            const uint32_t round = 2 * total - 2;
            at = (position_ - 1) % round;
            if (at >= total) at = round - at;
        }
        playNote(order[at % count_], static_cast<int>(at / count_));
    }

    static constexpr size_t kMaxKeys = 32;
    std::array<Key, kMaxKeys> keys_{};  // In the order they were played.
    size_t count_ = 0;
    uint32_t position_ = 0;
    StepClock clock_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.arp";
        p.name = "Beleth Arp";
        p.description = "MIDI: arpeggiator that follows the song";
        p.noteEffect = true;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT};
        p.params = {
            choice(kPattern, "pattern", "Pattern", {"Up", "Down", "Up and down", "As played", "Random", "Chord"}, Up),
            choice(kRate, "rate", "Rate", noteLengthNames(), 2),
            integer(kOctaves, "octaves", "Octaves", 1, 4, 1),
            percent(kLength, "length", "Note length", 5.0, 100.0, 60.0),
            percent(kSwing, "swing", "Swing", 50.0, 75.0, 50.0),
            toggle(kHold, "hold", "Hold", false),
            choice(kStart, "start", "Start", {"With the song", "At once"}, 0),
        };
        p.presets = {
            {"Rising sixteenths", "The classic, over two octaves", {{"octaves", 2}, {"length", 50}}},
            {"Up and down eighths",
             "Broken chords, like a pianist's left hand",
             {{"pattern", "Up and down"}, {"rate", "1/8"}, {"length", 95}}},
            {"Pulse",
             "Repeats the whole chord, short: house and techno stabs",
             {{"pattern", "Chord"}, {"rate", "1/16"}, {"length", 35}}},
            {"Shuffled bass",
             "Hold one low key: octaves with a triplet feel",
             {{"rate", "1/8"}, {"octaves", 2}, {"length", 55}, {"swing", 66.6}}},
            {"Triplets", "Three notes against the beat", {{"rate", "1/8 T"}, {"length", 70}}},
            {"Sparkle",
             "Random notes over three octaves, for plucks with an echo",
             {{"pattern", "Random"}, {"octaves", 3}, {"length", 25}}},
            {"Hands free",
             "Keeps playing after you let go, until the next chord",
             {{"pattern", "As played"}, {"rate", "1/8"}, {"hold", true}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ArpProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<KeyboardGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::arp
