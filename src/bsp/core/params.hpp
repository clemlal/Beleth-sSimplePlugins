// SPDX-License-Identifier: MIT
// Parameter descriptions and the lock-free store shared by the audio thread, the UI and the host.
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bsp {

enum class Unit {
    None,
    Decibel,
    Hertz,
    Milliseconds,
    Seconds,
    Percent,
    Ratio,
    Semitones,
    Cents,
    Beats,
    Key,
    Degrees,
    Loudness
};
enum class Scale { Linear, Log, Stepped };

struct ParamInfo {
    uint32_t id = 0;   // Stable forever: hosts store automation against it.
    std::string key;   // Stable forever: presets and sessions store values against it.
    std::string name;  // Shown to the user, free to change.
    std::string page;  // UI tab. Empty means "always visible".
    double min = 0.0;
    double max = 1.0;
    double def = 0.0;
    Unit unit = Unit::None;
    Scale scale = Scale::Linear;
    bool minIsSilence = false;         // Decibel parameters whose minimum means "off" (-inf).
    std::vector<std::string> choices;  // Stepped parameters with named values.

    bool isStepped() const { return scale == Scale::Stepped; }
    // True for everything the user sees as "-inf dB", so the display never disagrees with the sound.
    bool isSilence(double value) const { return minIsSilence && value < min + 0.05; }
    bool isToggle() const { return isStepped() && choices.empty() && min == 0.0 && max == 1.0; }

    double clamp(double value) const;
    // Position of a value on a 0..1 control. This is what hosts automate for continuous parameters.
    double toNormalized(double value) const;
    double fromNormalized(double normalized) const;

    std::string format(double value) const;
    bool parse(const std::string& text, double& value) const;
};

// Shorthand constructors, so plugin parameter tables stay readable.
ParamInfo decibels(uint32_t id, const char* key, const char* name, double min, double max, double def);
ParamInfo level(uint32_t id, const char* key, const char* name, double min, double max, double def);
ParamInfo hertz(uint32_t id, const char* key, const char* name, double min, double max, double def);
ParamInfo milliseconds(uint32_t id, const char* key, const char* name, double min, double max, double def);
ParamInfo percent(uint32_t id, const char* key, const char* name, double min, double max, double def);
ParamInfo linear(uint32_t id, const char* key, const char* name, double min, double max, double def, Unit unit);
ParamInfo logarithmic(uint32_t id, const char* key, const char* name, double min, double max, double def, Unit unit);
ParamInfo toggle(uint32_t id, const char* key, const char* name, bool def);
ParamInfo choice(uint32_t id, const char* key, const char* name, std::vector<std::string> choices, int def);
// A whole number, such as a count or a distance in semitones.
ParamInfo integer(uint32_t id, const char* key, const char* name, int min, int max, int def, Unit unit = Unit::None);
// A MIDI key, shown by its name. Middle C is C4.
ParamInfo keyNumber(uint32_t id, const char* key, const char* name, int def);
std::string keyName(int key);
ParamInfo onPage(const std::string& page, ParamInfo param);

// Values are plain units (dB, Hz, ms...). Reads and writes are safe from any thread.
class ParamStore {
public:
    explicit ParamStore(std::vector<ParamInfo> infos);

    size_t size() const { return infos_.size(); }
    const ParamInfo& info(size_t index) const { return infos_[index]; }
    const std::vector<ParamInfo>& infos() const { return infos_; }
    int indexOf(uint32_t id) const;
    int indexOf(const std::string& key) const;

    double get(uint32_t id) const;
    float getf(uint32_t id) const { return static_cast<float>(get(id)); }
    int geti(uint32_t id) const { return static_cast<int>(std::lround(get(id))); }
    bool on(uint32_t id) const { return get(id) >= 0.5; }
    // Decibel parameter as a linear gain. Honours minIsSilence.
    float gain(uint32_t id) const;

    void set(uint32_t id, double value);
    void resetToDefaults();

    // Free-form session data such as a file path. Never touched by the audio thread.
    void setText(const std::string& key, const std::string& value);
    std::string text(const std::string& key) const;
    // Changes whenever any text may have changed. Safe to poll from the audio thread.
    uint32_t textRevision() const { return textRevision_.load(std::memory_order_acquire); }

    std::string serialize() const;
    bool deserialize(const std::string& data);

private:
    std::vector<ParamInfo> infos_;
    std::map<uint32_t, size_t> byId_;
    std::unique_ptr<std::atomic<double>[]> values_;
    mutable std::mutex textMutex_;
    std::map<std::string, std::string> text_;
    std::atomic<uint32_t> textRevision_{0};
};

}  // namespace bsp
