// SPDX-License-Identifier: MIT
// Sixteen-step sequencer. Plays while a key is held, or along with the song.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::steps {

namespace {

constexpr uint32_t kSteps = 16;
constexpr int kRange = 24;
enum Id : uint32_t { kRate = 1, kCount, kLength, kSwing, kRun, kRoot };
constexpr uint32_t pitchParam(uint32_t step) { return 100 + step; }
constexpr uint32_t forceParam(uint32_t step) { return 200 + step; }
constexpr uint32_t holdParam(uint32_t step) { return 300 + step; }
enum Meter { kPlaying };

class StepsProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

    void reset() override {
        NoteEffect::reset();
        telemetry_.setMeter(kPlaying, -1.0f);
    }

private:
    struct Key {
        int channel, key;
    };

    void keyDown(int channel, int key, int) override {
        keyUp(channel, key);
        if (count_ == 0 && !params_.on(kRun)) {
            clock_.restart();
            position_ = 0;
        }
        if (count_ < keys_.size()) keys_[count_++] = {channel, key};
    }
    void keyUp(int channel, int key) override {
        const auto end = keys_.begin() + count_;
        count_ = static_cast<size_t>(
            std::remove_if(keys_.begin(), end, [&](const Key& k) { return k.channel == channel && k.key == key; }) -
            keys_.begin());
        if (count_ == 0 && !params_.on(kRun)) stopped();
    }
    void forget() override {
        count_ = 0;
        position_ = 0;
    }
    void stopped() override {
        if (count_ > 0) return;
        endNotes();
        telemetry_.setMeter(kPlaying, -1.0f);
    }

    void run(const AudioBlock& block) override {
        const bool withSong = params_.on(kRun);
        if (withSong ? !block.playing : count_ == 0) return;
        const double beats = kNoteLengths[params_.geti(kRate)].beats, swing = params_.get(kSwing) * 0.01;
        clock_.run(block, sampleRate_, beats, swing, true, [&](int64_t index, uint32_t frame, double length) {
            const auto count = static_cast<uint32_t>(params_.geti(kCount));
            // With the song, bar one always starts on step one. With a key, the pattern starts when it goes down.
            const uint32_t step =
                withSong ? static_cast<uint32_t>(((index % count) + count) % count) : position_++ % count;
            telemetry_.setMeter(kPlaying, static_cast<float>(step));
            const int force = params_.geti(forceParam(step));
            if (force == 0 || params_.on(holdParam(step))) return;
            // The steps marked "hold" after this one belong to its note.
            uint32_t held = 0;
            while (held + 1 < count && params_.on(holdParam((step + held + 1) % count))) ++held;
            const double share = params_.get(kLength) * 0.01;
            const Key base = count_ > 0 ? keys_[count_ - 1] : Key{0, params_.geti(kRoot)};
            play(base.channel, base.key + params_.geti(pitchParam(step)), force, frame,
                 static_cast<int64_t>(length * (held + share)));
        });
    }

    std::array<Key, 32> keys_{};  // The last one sets the pitch.
    size_t count_ = 0;
    uint32_t position_ = 0;
    StepClock clock_;
};

// The pattern itself: drag a column to change the value of the open tab.
class PatternGraph final : public Graph {
public:
    float height() const override { return 140.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const ParamStore& params = context.params;
        const float w = area.w / static_cast<float>(kSteps);
        const auto count = static_cast<uint32_t>(params.geti(kCount));
        const bool pitch = context.page != 1;
        if (pitch) canvas.line({area.x, area.centerY()}, {area.right(), area.centerY()}, theme::track);
        for (uint32_t i = 0; i < kSteps; ++i) {
            const Rect column = {area.x + w * static_cast<float>(i), area.y, w, area.h};
            if (i % 4 == 0 && i > 0) canvas.fillRect({column.x - 0.5f, area.y, 1.0f, area.h}, theme::track);
            if (static_cast<int>(playing_) == static_cast<int>(i)) canvas.fillRect(column, theme::grid);
            const bool hold = params.on(holdParam(i)), silent = params.geti(forceParam(i)) == 0;
            // A held step continues the note of the last step that started one.
            uint32_t source = i;
            for (uint32_t n = 0; n < count && params.on(holdParam(source)); ++n) source = (source + count - 1) % count;
            const Color colour = i >= count        ? theme::track
                                 : silent && !hold ? theme::track
                                                   : theme::accent.withAlpha(0.35f + 0.65f * force(params, source));
            if (pitch) {
                const float y = area.centerY() - static_cast<float>(params.geti(pitchParam(hold ? source : i))) *
                                                     (area.h - 12.0f) / static_cast<float>(2 * kRange);
                canvas.fillRect({column.x + (hold ? 0.0f : 3.0f), y - 3.0f, w - (hold ? 3.0f : 6.0f), 6.0f}, colour);
            } else {
                const float h = std::max(2.0f, force(params, i) * (area.h - 8.0f));
                canvas.fillRect({column.x + 3.0f, area.bottom() - h, w - 6.0f, h}, colour);
            }
        }
    }

    void pointerDown(const Pointer& pointer, Rect area, GraphContext& context) override {
        edited_ = -1;
        pointerDrag(pointer, area, context);
    }
    void pointerDrag(const Pointer& pointer, Rect area, GraphContext& context) override {
        const int step = std::clamp(static_cast<int>((pointer.position.x - area.x) / area.w * kSteps), 0,
                                    static_cast<int>(kSteps) - 1);
        const auto s = static_cast<uint32_t>(step);
        const float up = std::clamp((area.bottom() - pointer.position.y) / area.h, 0.0f, 1.0f);
        if (context.page == 2) {
            if (step != edited_) edit(context, holdParam(s), context.params.on(holdParam(s)) ? 0.0 : 1.0);
        } else if (context.page == 1) {
            edit(context, forceParam(s), pointer.reset ? 100.0 : std::round(up * 127.0f));
        } else {
            edit(context, pitchParam(s), pointer.reset ? 0.0 : std::round((2.0f * up - 1.0f) * kRange));
        }
        edited_ = step;
    }
    bool tick(GraphContext& context) override {
        const float now = context.telemetry.meter(kPlaying);
        return std::exchange(playing_, now) != now;
    }

private:
    static float force(const ParamStore& params, uint32_t step) { return params.getf(forceParam(step)) / 127.0f; }
    static void edit(GraphContext& context, uint32_t id, double value) {
        if (context.params.get(id) == value) return;
        context.edits.beginEdit(id);
        context.edits.changeParam(id, value);
        context.edits.endEdit(id);
    }
    float playing_ = -1.0f;
    int edited_ = -1;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.steps";
        p.name = "Beleth Steps";
        p.description = "MIDI: sixteen-step sequencer";
        p.noteEffect = true;
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT};
        for (uint32_t i = 0; i < kSteps; ++i) {
            const std::string number = std::to_string(i + 1), key = "step" + number, name = "Step " + number;
            p.params.push_back(onPage("Pitch", integer(pitchParam(i), (key + "_pitch").c_str(), name.c_str(), -kRange,
                                                       kRange, 0, Unit::Semitones)));
        }
        for (uint32_t i = 0; i < kSteps; ++i) {
            const std::string number = std::to_string(i + 1), key = "step" + number, name = "Step " + number;
            p.params.push_back(
                onPage("Force", integer(forceParam(i), (key + "_force").c_str(), name.c_str(), 0, 127, 100)));
        }
        for (uint32_t i = 0; i < kSteps; ++i) {
            const std::string number = std::to_string(i + 1), key = "step" + number, name = "Step " + number;
            p.params.push_back(onPage("Hold", toggle(holdParam(i), (key + "_hold").c_str(), name.c_str(), false)));
        }
        p.params.push_back(choice(kRun, "run", "Plays", {"Held key", "With song"}, 0));
        p.params.push_back(choice(kRate, "rate", "Rate", noteLengthNames(), 2));
        p.params.push_back(integer(kCount, "count", "Steps", 1, static_cast<int>(kSteps), 16));
        p.params.push_back(percent(kLength, "length", "Note length", 5.0, 100.0, 60.0));
        p.params.push_back(percent(kSwing, "swing", "Swing", 50.0, 75.0, 50.0));
        p.params.push_back(keyNumber(kRoot, "root", "Root key", 36));

        // One entry per step: the pitch, "." for silence, "-" to hold the note before.
        const auto pattern = [](const char* rate, std::vector<std::string> steps, std::vector<int> forces,
                                double length) {
            std::vector<Setting> s = {{"rate", rate}, {"count", steps.size()}, {"length", length}};
            for (size_t i = 0; i < steps.size(); ++i) {
                const std::string key = "step" + std::to_string(i + 1);
                if (steps[i] == ".")
                    s.push_back({key + "_force", 0});
                else if (steps[i] == "-")
                    s.push_back({key + "_hold", true});
                else
                    s.push_back({key + "_pitch", std::stoi(steps[i])});
                if (steps[i] != "." && steps[i] != "-" && !forces.empty())
                    s.push_back({key + "_force", forces[i % forces.size()]});
            }
            return s;
        };
        p.presets = {
            {"Octave bass", "Eighths that jump an octave, the engine of disco",
             pattern("1/8", {"0", "12", "0", "12", "0", "12", "0", "12"}, {110, 85}, 55)},
            {"Offbeat bass", "Leaves the beat to the kick, plays the three sixteenths after it",
             pattern("1/16", {".", "0", "0", "0", ".", "0", "0", "0", ".", "0", "0", "0", ".", "0", "0", "0"},
                     {100, 90, 105, 95}, 50)},
            {"Three against four", "Accents every three sixteenths: 3 3 3 3 2 2",
             pattern("1/16", {"0", "-", ".", "0", "-", ".", "0", "-", ".", "0", "-", ".", "0", "-", "0", "-"}, {}, 60)},
            {"Minor riff", "Root, third, fifth and seventh in a loop of sixteen",
             pattern("1/16", {"0", ".", "3", "0", ".", "7", "0", "3", "0", ".", "10", "7", ".", "3", "-", "."},
                     {110, 80, 95, 80}, 60)},
            {"Pentatonic loop of five", "Five steps against four beats, so it keeps shifting",
             pattern("1/16", {"0", "3", "7", "10", "12"}, {105, 85, 95, 85, 95}, 45)},
            {"Gate for chords", "Put it before Beleth Chord: a rhythm for held chords",
             pattern("1/16", {"0", ".", "0", "0", ".", "0", ".", "0", "0", ".", "0", ".", "0", "0", ".", "0"},
                     {110, 80, 95, 85}, 70)},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<StepsProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<PatternGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::steps
