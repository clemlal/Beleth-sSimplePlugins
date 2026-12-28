// SPDX-License-Identifier: MIT
// Shows the MIDI that passes through, and changes nothing.
#include <clap/plugin-features.h>

#include <deque>

#include "bsp/core/plugin.hpp"
#include "bsp/gui/editor.hpp"

namespace bsp::monitor {

namespace {

enum Id : uint32_t { kNotes = 1, kControllers, kPitch, kPrograms, kSystem, kPause };

class MonitorProcessor final : public Processor {
public:
    using Processor::Processor;
    void prepare(double sampleRate, uint32_t) override { sampleRate_ = sampleRate; }
    void reset() override {}
    void midi(const MidiMessage& m) override {
        telemetry_.logMidi(m, static_cast<double>(frames_) / sampleRate_);
        if (midiOut_ != nullptr) midiOut_->send(m);
    }
    void process(const AudioBlock& block) override {
        for (int c = 0; c < 2; ++c)
            if (block.out[c] != block.in[c]) std::copy_n(block.in[c], block.frames, block.out[c]);
        frames_ += block.frames;
    }

private:
    double sampleRate_ = 48000.0;
    uint64_t frames_ = 0;
};

std::string describe(const MidiMessage& m) {
    const std::string first = std::to_string(m.data1), second = std::to_string(m.data2);
    if (m.isNoteOn()) return "Note on   " + keyName(m.data1) + "   key " + first + "   velocity " + second;
    switch (m.kind()) {
        case 0x80:
        case 0x90: return "Note off   " + keyName(m.data1) + "   key " + first;
        case 0xA0: return "Key pressure   " + keyName(m.data1) + "   " + second;
        case 0xB0: return "Controller " + first + "   value " + second;
        case 0xC0: return "Program " + std::to_string(m.data1 + 1);
        case 0xD0: return "Channel pressure   " + first;
        case 0xE0: return "Pitch bend   " + std::to_string(((m.data2 << 7) | m.data1) - 8192);
        default: break;
    }
    const char* names[16] = {"System exclusive",
                             "Time code",
                             "Song position",
                             "Song select",
                             "",
                             "",
                             "Tune request",
                             "",
                             "Clock",
                             "",
                             "Start",
                             "Continue",
                             "Stop",
                             "",
                             "Active sensing",
                             "Reset"};
    return names[m.status & 15];
}

class LogGraph final : public Graph {
public:
    float height() const override { return 260.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        constexpr float kLine = 16.0f;
        // Filters apply to what was already received too.
        float y = area.bottom() - 11.0f;
        for (auto line = lines_.rbegin(); line != lines_.rend() && y > area.y + 4.0f; ++line) {
            const MidiMessage& m = line->message;
            const int kind = m.kind();
            const Id filter = m.isNote() || kind == 0xA0 ? kNotes
                              : kind == 0xB0             ? kControllers
                              : kind == 0xC0             ? kPrograms
                              : kind == 0xF0             ? kSystem
                                                         : kPitch;
            if (!context.params.on(filter)) continue;
            char time[32];
            const auto tenths = static_cast<unsigned long>(line->seconds * 1000.0);
            std::snprintf(time, sizeof(time), "%lu:%02lu.%03lu", tenths / 60000, tenths / 1000 % 60, tenths % 1000);
            canvas.text(area.x + 64.0f, y, time, 10.5f, theme::muted, Align::Right);
            if (kind != 0xF0)
                canvas.text(area.x + 98.0f, y, "ch " + std::to_string(m.channel() + 1), 10.5f, theme::muted,
                            Align::Right);
            canvas.text(area.x + 110.0f, y, describe(m), 10.5f, m.isNoteOn() ? theme::accent : theme::text);
            y -= kLine;
        }
        if (lines_.empty())
            canvas.text(area.centerX(), area.centerY(), "Waiting for MIDI", 11.0f, theme::muted, Align::Center);
    }

    bool tick(GraphContext& context) override {
        const uint32_t end = context.telemetry.logPosition();
        if (context.params.on(kPause)) {
            position_ = end;
            return false;
        }
        const bool changed = position_ != end;
        // After a flood only the newest messages are still there.
        if (end - position_ > Telemetry::kLogSize / 2) position_ = end - Telemetry::kLogSize / 2;
        for (; position_ != end; ++position_) lines_.push_back(context.telemetry.logged(position_));
        while (lines_.size() > 2000) lines_.pop_front();
        return changed;
    }

private:
    std::deque<Telemetry::LoggedMidi> lines_;
    uint32_t position_ = 0;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.monitor";
        p.name = "Beleth Monitor";
        p.description = "MIDI: shows every message that passes through";
        p.noteEffect = true;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, CLAP_PLUGIN_FEATURE_ANALYZER};
        p.params = {
            toggle(kNotes, "notes", "Notes", true),
            toggle(kControllers, "controllers", "Controllers", true),
            toggle(kPitch, "pitch", "Bend, pressure", true),
            toggle(kPrograms, "programs", "Programs", true),
            toggle(kSystem, "system", "Clock, system", false),
            toggle(kPause, "pause", "Pause", false),
        };
        p.presets = {
            {"Only notes",
             "Is the keyboard connected at all?",
             {{"controllers", false}, {"pitch", false}, {"programs", false}}},
            {"Only controllers",
             "Which number does this knob send?",
             {{"notes", false}, {"pitch", false}, {"programs", false}}},
            {"Everything", "With the clock, to check the sync of hardware", {{"system", true}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<MonitorProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<LogGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::monitor
