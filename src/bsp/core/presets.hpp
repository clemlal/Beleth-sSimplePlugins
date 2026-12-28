// SPDX-License-Identifier: MIT
// Factory presets come from the plugin's table, user presets are small text files in one folder per plugin.
#pragma once

#include <string>
#include <vector>

#include "bsp/core/plugin.hpp"

namespace bsp {

constexpr const char* kPresetExtension = "belethpreset";

// Value of one setting for its parameter. False when the text means nothing or the number is out of range.
bool resolve(const ParamInfo& param, const Setting& setting, double& value);
// A complete set of values: what the preset names, and the default for everything else.
std::vector<double> presetValues(const PluginInfo& info, const Preset& preset);

// Where this user's presets for a plugin live, in UTF-8. Empty when the system does not say.
std::string userPresetFolder(const PluginInfo& info);

// Main thread only.
class PresetBank {
public:
    struct Entry {
        std::string name;
        std::string note;
        std::string path;  // User presets only.
        bool isUser() const { return !path.empty(); }
    };

    PresetBank(const PluginInfo& info, ParamStore& params, std::string folder);

    // "Default", then the factory presets, then the user's own by name.
    const std::vector<Entry>& entries() const { return entries_; }
    const std::string& folder() const { return folder_; }
    void refresh();
    // Creates the folder when needed, so that a dialog can start in it.
    bool prepareFolder() const;

    bool load(size_t index);
    // Steps through the list and wraps around at both ends.
    bool step(int direction);
    // Adds the extension when it is missing. Overwrites, because the save dialog has already asked.
    bool save(std::string path);

    // Entry the sound came from, or -1.
    int current() const;
    std::string currentName() const;
    // True once a value has moved away from the loaded preset.
    bool isModified();

private:
    std::vector<double> valuesOf(const Entry& entry, size_t index) const;
    void remember(const Entry& entry);

    const PluginInfo& info_;
    ParamStore& params_;
    std::string folder_;
    std::vector<Entry> entries_;
    size_t factoryCount_ = 0;

    std::vector<double> reference_;  // Empty when there is nothing to compare with.
    uint32_t referenceRevision_ = ~0u;
};

}  // namespace bsp
