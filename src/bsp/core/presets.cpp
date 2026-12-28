// SPDX-License-Identifier: MIT
#include "bsp/core/presets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace bsp {

namespace {

namespace fs = std::filesystem;

// Saved with the session, so the window still shows the name after a project is opened again.
constexpr const char* kPresetKey = "preset";
constexpr const char* kFactoryPrefix = "factory/";
constexpr const char* kUserPrefix = "user/";

fs::path fromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }
std::string toUtf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

fs::path dataFolder() {
#if defined(_WIN32)
    const wchar_t* roaming = _wgetenv(L"APPDATA");
    return roaming != nullptr ? fs::path(roaming) / "Beleth" / "Presets" : fs::path();
#else
    const char* home = std::getenv("HOME");
#if defined(__APPLE__)
    return home != nullptr ? fs::path(home) / "Library/Audio/Presets/Beleth" : fs::path();
#else
    const char* data = std::getenv("XDG_DATA_HOME");
    if (data != nullptr && *data == '/') return fs::path(data) / "beleth/presets";
    return home != nullptr ? fs::path(home) / ".local/share/beleth/presets" : fs::path();
#endif
#endif
}

bool readFile(const std::string& path, std::string& data) {
    std::ifstream in(fromUtf8(path), std::ios::binary);
    if (!in) return false;
    // A real preset is a few kilobytes. Never load something huge that was renamed by mistake.
    constexpr size_t kLimit = 1 << 20;
    data.resize(kLimit);
    in.read(data.data(), static_cast<std::streamsize>(kLimit));
    data.resize(static_cast<size_t>(in.gcount()));
    data.erase(std::remove(data.begin(), data.end(), '\r'), data.end());
    return true;
}

}  // namespace

bool resolve(const ParamInfo& param, const Setting& setting, double& value) {
    value = setting.value;
    if (!setting.text.empty() && !param.parse(setting.text, value)) return false;
    return std::fabs(param.clamp(value) - value) < 1e-9;
}

std::vector<double> presetValues(const PluginInfo& info, const Preset& preset) {
    std::vector<double> values;
    for (const ParamInfo& p : info.params) {
        double value = p.def;
        for (const Setting& s : preset.settings)
            if (s.key == p.key && !resolve(p, s, value)) value = p.def;
        values.push_back(value);
    }
    return values;
}

std::string userPresetFolder(const PluginInfo& info) {
    const fs::path base = dataFolder();
    return base.empty() ? std::string() : toUtf8(base / fromUtf8(info.name));
}

PresetBank::PresetBank(const PluginInfo& info, ParamStore& params, std::string folder)
    : info_(info), params_(params), folder_(std::move(folder)) {
    entries_.push_back({"Default", "Every control at its starting value", ""});
    for (const Preset& p : info_.presets) entries_.push_back({p.name, p.note, ""});
    factoryCount_ = entries_.size();
}

void PresetBank::refresh() {
    entries_.resize(factoryCount_);
    if (folder_.empty()) return;
    std::error_code error;
    for (fs::directory_iterator file(fromUtf8(folder_), error), end; !error && file != end; file.increment(error))
        if (file->path().extension() == std::string(".") + kPresetExtension)
            entries_.push_back({toUtf8(file->path().stem()), "", toUtf8(file->path())});
    std::sort(entries_.begin() + static_cast<std::ptrdiff_t>(factoryCount_), entries_.end(),
              [](const Entry& a, const Entry& b) { return a.name < b.name; });
}

bool PresetBank::prepareFolder() const {
    if (folder_.empty()) return false;
    std::error_code error;
    fs::create_directories(fromUtf8(folder_), error);
    return fs::is_directory(fromUtf8(folder_), error);
}

std::vector<double> PresetBank::valuesOf(const Entry& entry, size_t index) const {
    if (!entry.isUser()) return presetValues(info_, index == 0 ? Preset{} : info_.presets[index - 1]);
    std::string data;
    ParamStore other(info_.params);
    if (!readFile(entry.path, data) || !other.deserialize(data)) return {};
    std::vector<double> values;
    for (const ParamInfo& p : info_.params) values.push_back(other.get(p.id));
    return values;
}

void PresetBank::remember(const Entry& entry) {
    params_.setText(kPresetKey, (entry.isUser() ? kUserPrefix : kFactoryPrefix) + entry.name);
}

bool PresetBank::load(size_t index) {
    if (index >= entries_.size()) return false;
    const Entry entry = entries_[index];
    if (entry.isUser()) {
        std::string data;
        if (!readFile(entry.path, data)) return false;
        // The second line says which plugin the file is for.
        if (data.find("\nplugin " + info_.id + "\n") == std::string::npos || !params_.deserialize(data)) return false;
    } else {
        const std::vector<double> values = valuesOf(entry, index);
        for (size_t i = 0; i < values.size(); ++i) params_.set(info_.params[i].id, values[i]);
    }
    remember(entry);
    return true;
}

bool PresetBank::step(int direction) {
    const int count = static_cast<int>(entries_.size());
    const int from = current();
    if (from < 0) return load(direction > 0 ? 0 : static_cast<size_t>(count - 1));
    return load(static_cast<size_t>((from + direction + count) % count));
}

bool PresetBank::save(std::string path) {
    const std::string extension = std::string(".") + kPresetExtension;
    if (path.size() <= extension.size() ||
        path.compare(path.size() - extension.size(), extension.size(), extension) != 0)
        path += extension;
    const Entry entry = {toUtf8(fromUtf8(path).stem()), "", path};
    const std::string previous = params_.text(kPresetKey);
    remember(entry);
    std::string data = params_.serialize();
    data.insert(data.find('\n') + 1, "plugin " + info_.id + "\n");
    std::ofstream out(fromUtf8(path), std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    if (!out) {
        params_.setText(kPresetKey, previous);
        return false;
    }
    refresh();
    return true;
}

int PresetBank::current() const {
    const std::string key = params_.text(kPresetKey);
    if (key.empty()) return 0;  // Nothing loaded yet: the sound started from the defaults.
    for (size_t i = 0; i < entries_.size(); ++i)
        if (key == (entries_[i].isUser() ? kUserPrefix : kFactoryPrefix) + entries_[i].name) return static_cast<int>(i);
    return -1;
}

std::string PresetBank::currentName() const {
    const std::string key = params_.text(kPresetKey);
    return key.empty() ? entries_.front().name : key.substr(key.find('/') + 1);
}

bool PresetBank::isModified() {
    if (referenceRevision_ != params_.textRevision()) {
        referenceRevision_ = params_.textRevision();
        const int index = current();
        const auto i = static_cast<size_t>(std::max(0, index));
        reference_ = index < 0 ? std::vector<double>() : valuesOf(entries_[i], i);
    }
    for (size_t i = 0; i < reference_.size(); ++i) {
        const ParamInfo& p = info_.params[i];
        // Hosts store normalised values, so allow for a little rounding.
        if (std::fabs(p.toNormalized(params_.get(p.id)) - p.toNormalized(reference_[i])) > 1e-5) return true;
    }
    return false;
}

}  // namespace bsp
