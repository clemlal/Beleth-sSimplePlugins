// SPDX-License-Identifier: MIT
// What a plugin has to provide: a parameter table, a Processor, and optionally a graph for its window.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "bsp/core/midi.hpp"
#include "bsp/core/params.hpp"

namespace bsp {

class Graph;

// Audio is stereo, except for plugins that offer other output layouts. Input and output may point to the same memory.
struct AudioBlock {
    static constexpr size_t kMaxOutputs = 12;
    const float* in[2] = {nullptr, nullptr};    // Silence for instruments.
    const float* side[2] = {nullptr, nullptr};  // Null when no sidechain is connected.
    float* out[kMaxOutputs] = {};               // As many as the layout has speakers, never null.
    uint32_t frames = 0;
    double tempo = 120.0;
    bool playing = false;
    double beat = 0.0;  // Position in the song in quarter notes, when it is playing.
};

// Values going from the audio thread to the window, and clicks coming back. Losing one is harmless.
class Telemetry {
public:
    static constexpr size_t kMeters = 16;
    static constexpr size_t kScopeSize = 8192;  // Power of two.

    void setMeter(size_t index, float value) { meters_[index].store(value, std::memory_order_relaxed); }
    float meter(size_t index) const { return meters_[index].load(std::memory_order_relaxed); }

    void pushScope(const float* left, const float* right, uint32_t frames) {
        uint32_t position = scopePosition_.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < frames; ++i) {
            scope_[position & (kScopeSize - 1)].store(0.5f * (left[i] + right[i]), std::memory_order_relaxed);
            ++position;
        }
        scopePosition_.store(position, std::memory_order_release);
    }
    void readScope(float* destination, size_t count) const {
        const uint32_t end = scopePosition_.load(std::memory_order_acquire);
        for (size_t i = 0; i < count; ++i)
            destination[i] = scope_[(end - count + i) & (kScopeSize - 1)].load(std::memory_order_relaxed);
    }

    // The keys that are down, for the keyboard that MIDI plugins draw.
    enum KeySide { Input, Output };
    void setKey(KeySide side, int key, bool down) {
        std::atomic<uint64_t>& word = keys_[static_cast<size_t>(side * 2 + (key >> 6))];
        const uint64_t bit = uint64_t{1} << (key & 63);
        if (down)
            word.fetch_or(bit, std::memory_order_relaxed);
        else
            word.fetch_and(~bit, std::memory_order_relaxed);
    }
    bool key(KeySide side, int key) const {
        return (keys_[static_cast<size_t>(side * 2 + (key >> 6))].load(std::memory_order_relaxed) >> (key & 63)) & 1u;
    }
    uint64_t keyBits(size_t word) const { return keys_[word].load(std::memory_order_relaxed); }
    void clearKeys() {
        for (std::atomic<uint64_t>& word : keys_) word.store(0, std::memory_order_relaxed);
    }

    // The other way round: a key clicked in the window, to be played by the audio thread.
    void pressKey(int key) {
        pressed_[static_cast<size_t>(key >> 6)].fetch_or(uint64_t{1} << (key & 63), std::memory_order_relaxed);
    }
    bool takePressed(int key) {
        std::atomic<uint64_t>& word = pressed_[static_cast<size_t>(key >> 6)];
        const uint64_t bit = uint64_t{1} << (key & 63);
        return (word.load(std::memory_order_relaxed) & bit) != 0 &&
               (word.fetch_and(~bit, std::memory_order_relaxed) & bit) != 0;
    }

    // The last messages, for the MIDI monitor.
    static constexpr uint32_t kLogSize = 512;  // Power of two.
    struct LoggedMidi {
        MidiMessage message;
        double seconds;
    };
    void logMidi(const MidiMessage& m, double seconds) {
        const uint32_t at = logPosition_.load(std::memory_order_relaxed);
        const auto time = static_cast<uint64_t>(seconds * 1000.0);
        log_[at & (kLogSize - 1)].store((time << 24) | static_cast<uint64_t>(m.status << 16 | m.data1 << 8 | m.data2),
                                        std::memory_order_relaxed);
        logPosition_.store(at + 1, std::memory_order_release);
    }
    uint32_t logPosition() const { return logPosition_.load(std::memory_order_acquire); }
    LoggedMidi logged(uint32_t position) const {
        const uint64_t packed = log_[position & (kLogSize - 1)].load(std::memory_order_relaxed);
        return {{static_cast<uint8_t>(packed >> 16), static_cast<uint8_t>(packed >> 8), static_cast<uint8_t>(packed)},
                static_cast<double>(packed >> 24) * 0.001};
    }

    // Curves worked out by the audio thread, such as spectra. What the points mean is up to the plugin.
    static constexpr size_t kCurves = 3, kCurvePoints = 128;
    void setCurve(size_t curve, size_t point, float value) {
        curves_[curve * kCurvePoints + point].store(value, std::memory_order_relaxed);
    }
    float curve(size_t curve, size_t point) const {
        return curves_[curve * kCurvePoints + point].load(std::memory_order_relaxed);
    }

    // Which of PluginInfo::outputLayouts is in use. Only changes while audio is stopped.
    void setOutputLayout(size_t index) { outputLayout_.store(index, std::memory_order_relaxed); }
    size_t outputLayout() const { return outputLayout_.load(std::memory_order_relaxed); }

    void setSampleRate(double rate) { sampleRate_.store(rate, std::memory_order_relaxed); }
    double sampleRate() const { return sampleRate_.load(std::memory_order_relaxed); }

private:
    std::array<std::atomic<float>, kMeters> meters_{};
    std::array<std::atomic<float>, kScopeSize> scope_{};
    std::atomic<uint32_t> scopePosition_{0};
    std::array<std::atomic<uint64_t>, 4> keys_{};
    std::array<std::atomic<uint64_t>, 2> pressed_{};
    std::array<std::atomic<uint64_t>, kLogSize> log_{};
    std::atomic<uint32_t> logPosition_{0};
    std::array<std::atomic<float>, kCurves * kCurvePoints> curves_{};
    std::atomic<double> sampleRate_{48000.0};
    std::atomic<size_t> outputLayout_{0};
};

class Processor {
public:
    Processor(ParamStore& params, Telemetry& telemetry) : params_(params), telemetry_(telemetry) {}
    virtual ~Processor() = default;
    Processor(const Processor&) = delete;
    Processor& operator=(const Processor&) = delete;

    // Main thread, audio stopped. The only place allowed to allocate for the audio thread.
    virtual void prepare(double sampleRate, uint32_t maxFrames) = 0;
    // Clears delay lines and envelopes, keeps settings.
    virtual void reset() = 0;
    // Audio thread: no locks, no allocation, no system calls.
    virtual void process(const AudioBlock& block) = 0;

    // Every MIDI message. Instruments usually leave this alone and use the three functions below.
    virtual void midi(const MidiMessage& m) {
        if (m.isNoteOn())
            noteOn(m.data1, static_cast<float>(m.data2) / 127.0f);
        else if (m.isNoteOff())
            noteOff(m.data1);
        else if (m.kind() == 0xE0)
            pitchBend(static_cast<float>(((m.data2 << 7) | m.data1) - 8192) / 8192.0f * 2.0f);
        else if (m.isAllNotesOff())
            noteOff(-1);
    }
    virtual void noteOn(int /*key*/, float /*velocity*/) {}
    virtual void noteOff(int /*key*/) {}
    virtual void pitchBend(float /*semitones*/) {}

    // Latency for the current settings. Read when audio starts; the host restarts the plugin when it changes.
    virtual uint32_t latency(double /*sampleRate*/) const { return 0; }
    // How long the sound goes on after its input or notes have ended, down to -80 dB. Latency and the first 100 ms are
    // added by the host layer, which covers ordinary filters.
    virtual uint32_t tail() const { return 0; }
    static constexpr uint32_t kEndless = 0x7FFFFFFF;

    // Slow work (loading files...). Called on the main thread whenever wantsMainThread() returned true.
    virtual bool wantsMainThread() const { return false; }
    // Text stored in params_ here is saved with the session.
    virtual void runOnMainThread() {}

    // Where plugins that send MIDI put it. Valid while audio runs.
    void setMidiOut(MidiOut* out) { midiOut_ = out; }

protected:
    ParamStore& params_;
    Telemetry& telemetry_;
    MidiOut* midiOut_ = nullptr;
};

// One setting of a preset, as a number in plain units or as the text the window shows, like "1/8 dotted".
struct Setting {
    template <typename Number, typename = std::enable_if_t<std::is_arithmetic_v<Number>>>
    Setting(std::string k, Number v) : key(std::move(k)), value(static_cast<double>(v)) {}
    Setting(std::string k, const char* t) : key(std::move(k)), text(t) {}
    std::string key;
    double value = 0.0;
    std::string text;
};

struct Preset {
    std::string name;
    std::string note;               // One short line: when to use it, or why it is set that way.
    std::vector<Setting> settings;  // Everything not listed keeps its default.
};

// Where the output channels go: CLAP_SURROUND_FL and so on, in the order of the channels.
struct SpeakerLayout {
    std::string name;
    std::vector<uint8_t> speakers;
};

struct PluginInfo {
    std::string id;  // Stable forever.
    std::string name;
    std::string description;
    bool instrument = false;
    bool noteEffect = false;  // Receives and sends MIDI, and passes audio through.
    bool notesIn = false;     // An audio effect that also listens to MIDI...
    bool notesOut = false;    // ...or also sends some.
    bool sidechain = false;
    std::vector<const char*> features;  // CLAP feature strings.
    std::vector<ParamInfo> params;
    std::vector<Preset> presets;  // Hosts refer to them by position: only ever add at the end.
    std::function<std::unique_ptr<Processor>(ParamStore&, Telemetry&)> createProcessor;
    std::function<std::unique_ptr<Graph>()> createGraph;  // Optional.
    int columns = 1;
    // For plugins with more than two outputs. The host picks one, or gets the usual one.
    std::vector<SpeakerLayout> outputLayouts;
    size_t usualLayout = 0;
    // Optional button that loads a file; its path is stored under this text key.
    std::string fileKey;
    std::string fileLabel;
    uint32_t fileParam = 0;  // The choice whose first value is "Your file". Opening a file selects it.

    bool receivesNotes() const { return instrument || noteEffect || notesIn; }
    bool sendsNotes() const { return noteEffect || notesOut; }
};

}  // namespace bsp
