// SPDX-License-Identifier: MIT
// Sends controllers, programs and pitch bend, by hand or from automation.
#include <clap/plugin-features.h>

#include "bsp/core/note_effect.hpp"

namespace bsp::control {

namespace {

constexpr uint32_t kSlots = 6;
enum Id : uint32_t { kChannel = 1, kThrough, kSendProgram, kProgram, kSendBank, kBankHigh, kBankLow, kSendBend, kBend };
constexpr uint32_t numberParam(uint32_t slot) { return 20 + 2 * slot; }
constexpr uint32_t valueParam(uint32_t slot) { return 21 + 2 * slot; }

// The controllers that the MIDI 1.0 specification gives a meaning.
std::string controllerName(int number) {
    const std::pair<int, const char*> known[] = {
        {0, "Bank select"}, {1, "Mod wheel"},      {2, "Breath"},      {4, "Foot"},        {5, "Glide time"},
        {7, "Volume"},      {8, "Balance"},        {10, "Pan"},        {11, "Expression"}, {64, "Sustain"},
        {65, "Glide"},      {66, "Sostenuto"},     {67, "Soft pedal"}, {68, "Legato"},     {71, "Resonance"},
        {72, "Release"},    {73, "Attack"},        {74, "Brightness"}, {75, "Decay"},      {76, "Vibrato rate"},
        {77, "Vibrato"},    {78, "Vibrato delay"}, {91, "Reverb"},     {92, "Tremolo"},    {93, "Chorus"},
        {94, "Detune"},     {95, "Phaser"}};
    for (const auto& [n, name] : known)
        if (n == number) return std::to_string(number) + " " + name;
    return std::to_string(number);
}

class ControlProcessor final : public NoteEffect {
public:
    using NoteEffect::NoteEffect;

private:
    // Everything this plugin can say, as it was last said. -1 means never.
    struct Said {
        int channel = -1, bank = -1, program = -1, bend = -1;
        std::array<int, kSlots> number{}, value{};
        Said() {
            number.fill(-1);
            value.fill(-1);
        }
    };

    void keyDown(int channel, int key, int velocity) override {
        if (params_.on(kThrough)) held_.at(channel, key) = press(channel, key, velocity);
    }
    void keyUp(int channel, int key) override { release(held_.at(channel, key)); }
    void other(const MidiMessage& m) override {
        if (params_.on(kThrough)) send(m);
    }
    void forget() override {
        held_.clear();
        said_ = Said();
    }
    // Instruments may have been reset while the song stood still, so say everything again.
    void stopped() override { said_ = Said(); }

    void run(const AudioBlock&) override {
        const int channel = params_.geti(kChannel);
        if (said_.channel != channel) said_ = Said();
        said_.channel = channel;

        // Instruments only switch banks when the program follows.
        const int bank = params_.on(kSendBank) ? params_.geti(kBankHigh) * 128 + params_.geti(kBankLow) : -1;
        const int program = params_.on(kSendProgram) ? params_.geti(kProgram) - 1 : -1;
        if (program >= 0 && (bank != said_.bank || program != said_.program)) {
            if (bank >= 0) {
                send(MidiMessage::controller(channel, 0, bank / 128));
                send(MidiMessage::controller(channel, 32, bank % 128));
            }
            send(MidiMessage::make(0xC0, channel, program, 0));
        }
        said_.bank = bank;
        said_.program = program;

        const int bend = params_.on(kSendBend)
                             ? std::clamp(8192 + static_cast<int>(std::lround(params_.get(kBend) * 81.92)), 0, 16383)
                         : said_.bend < 0 ? -1
                                          : 8192;  // Back to the middle when switched off.
        if (bend >= 0 && bend != said_.bend) send(MidiMessage::make(0xE0, channel, bend & 127, bend >> 7));
        said_.bend = params_.on(kSendBend) ? bend : -1;

        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            const int number = params_.geti(numberParam(slot)) - 1, value = params_.geti(valueParam(slot));
            if (number >= 0 && (number != said_.number[slot] || value != said_.value[slot]))
                send(MidiMessage::controller(channel, number, value));
            said_.number[slot] = number;
            said_.value[slot] = value;
        }
    }

    Said said_;
    PerKey<Pressed> held_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.control";
        p.name = "Beleth Control";
        p.description = "MIDI: sends controllers, program changes and pitch bend";
        p.noteEffect = true;
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY};
        std::vector<std::string> channels, controllers = {"Off"};
        for (int channel = 1; channel <= 16; ++channel) channels.push_back(std::to_string(channel));
        for (int number = 0; number < 120; ++number) controllers.push_back(controllerName(number));
        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            const std::string number = std::to_string(slot + 1);
            p.params.push_back(choice(numberParam(slot), ("number" + number).c_str(), ("Controller " + number).c_str(),
                                      controllers, 0));
            p.params.push_back(
                integer(valueParam(slot), ("value" + number).c_str(), ("Value " + number).c_str(), 0, 127, 0));
        }
        for (ParamInfo& param : p.params) param.page = "Controllers";
        for (const ParamInfo& param : {
                 toggle(kSendProgram, "send_program", "Send program", false),
                 integer(kProgram, "program", "Program", 1, 128, 1),
                 toggle(kSendBank, "send_bank", "Send bank", false),
                 integer(kBankHigh, "bank_high", "Bank MSB", 0, 127, 0),
                 integer(kBankLow, "bank_low", "Bank LSB", 0, 127, 0),
                 toggle(kSendBend, "send_bend", "Send bend", false),
                 linear(kBend, "bend", "Pitch bend", -100.0, 100.0, 0.0, Unit::Percent),
             })
            p.params.push_back(onPage("Program and pitch", param));
        p.params.push_back(choice(kChannel, "channel", "Channel", channels, 0));
        p.params.push_back(toggle(kThrough, "through", "Pass through", true));
        p.presets = {
            {"Orchestra",
             "Mod wheel for dynamics, expression for phrases: two lanes to draw",
             {{"number1", "1 Mod wheel"}, {"value1", 64}, {"number2", "11 Expression"}, {"value2", 127}}},
            {"Synth filter",
             "The standard numbers for cutoff, resonance, attack and release",
             {{"number1", "74 Brightness"},
              {"value1", 64},
              {"number2", "71 Resonance"},
              {"value2", 64},
              {"number3", "73 Attack"},
              {"value3", 64},
              {"number4", "72 Release"},
              {"value4", 64}}},
            {"Mixer of a hardware synth",
             "Volume at 100 and pan in the centre, the MIDI defaults",
             {{"number1", "7 Volume"},
              {"value1", 100},
              {"number2", "10 Pan"},
              {"value2", 64},
              {"number3", "91 Reverb"},
              {"value3", 40},
              {"number4", "93 Chorus"},
              {"value4", 0}}},
            {"General MIDI piano", "Program 1 on channel 1", {{"send_program", true}, {"program", 1}}},
            {"General MIDI bass", "Fingered bass, program 34", {{"send_program", true}, {"program", 34}}},
            {"General MIDI strings", "String ensemble, program 49", {{"send_program", true}, {"program", 49}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ControlProcessor>(s, t); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::control
