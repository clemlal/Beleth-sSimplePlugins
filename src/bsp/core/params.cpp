// SPDX-License-Identifier: MIT
#include "bsp/core/params.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace bsp {

namespace {

constexpr const char* kStateHeader = "beleth-state 1";

// Hosts may change the C locale, so numbers never go through printf or strtod here.
std::string fixed(double value, int decimals) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(decimals) << value;
    std::string text = out.str();
    if (text.find_first_not_of("-0.") == std::string::npos && text[0] == '-') text.erase(0, 1);
    return text;
}

// Three significant digits. The limits sit where rounding reaches the next power of ten, so a displayed value always
// reads back as the same text.
constexpr double kShowsAsThousand = 999.5;
int decimalsFor(double value) {
    const double magnitude = std::fabs(value);
    return magnitude < 9.995 ? 2 : magnitude < 99.95 ? 1 : 0;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

ParamInfo make(uint32_t id, const char* key, const char* name, double min, double max, double def, Unit unit,
               Scale scale) {
    ParamInfo p;
    p.id = id;
    p.key = key;
    p.name = name;
    p.min = min;
    p.max = max;
    p.def = def;
    p.unit = unit;
    p.scale = scale;
    return p;
}

}  // namespace

double ParamInfo::clamp(double value) const {
    if (!std::isfinite(value)) return def;
    value = std::min(max, std::max(min, value));
    return isStepped() ? std::round(value) : value;
}

double ParamInfo::toNormalized(double value) const {
    value = clamp(value);
    if (max <= min) return 0.0;
    if (scale == Scale::Log) return std::log(value / min) / std::log(max / min);
    return (value - min) / (max - min);
}

double ParamInfo::fromNormalized(double normalized) const {
    normalized = std::min(1.0, std::max(0.0, normalized));
    if (normalized >= 1.0) return max;
    if (scale == Scale::Log) return clamp(min * std::pow(max / min, normalized));
    return clamp(min + normalized * (max - min));
}

std::string ParamInfo::format(double value) const {
    value = clamp(value);
    if (!choices.empty()) {
        const auto index = static_cast<size_t>(value - min);
        return index < choices.size() ? choices[index] : std::string();
    }
    if (isToggle()) return value >= 0.5 ? "On" : "Off";
    switch (unit) {
        case Unit::Decibel:
            if (isSilence(value)) return "-inf dB";
            return fixed(value, 1) + " dB";
        case Unit::Hertz:
            return value >= kShowsAsThousand ? fixed(value / 1000.0, 2) + " kHz"
                                             : fixed(value, value < 9.995   ? 2
                                                            : value < 99.95 ? 1
                                                                            : 0) +
                                                   " Hz";
        case Unit::Milliseconds:
            return value >= kShowsAsThousand ? fixed(value / 1000.0, 2) + " s"
                                             : fixed(value, decimalsFor(value)) + " ms";
        case Unit::Seconds: return fixed(value, 2) + " s";
        case Unit::Percent: return fixed(value, 0) + " %";
        case Unit::Ratio: return fixed(value, 1) + ":1";
        case Unit::Semitones: return fixed(value, isStepped() ? 0 : 1) + " st";
        case Unit::Cents: return fixed(value, 0) + " ct";
        case Unit::Beats: return fixed(value, 2) + " beats";
        case Unit::Degrees: return fixed(value, 0) + "\u00b0";
        case Unit::Loudness: return fixed(value, 1) + " LUFS";
        case Unit::Key: return value < 0.0 ? "Automatic" : keyName(static_cast<int>(value));
        case Unit::None: break;
    }
    return fixed(value, isStepped() || max >= 100.0 ? 0 : 2);
}

bool ParamInfo::parse(const std::string& text, double& value) const {
    const std::string wanted = lower(text);
    for (size_t i = 0; i < choices.size(); ++i) {
        if (lower(choices[i]) == wanted) {
            value = min + static_cast<double>(i);
            return true;
        }
    }
    if (isToggle() && (wanted == "on" || wanted == "off")) {
        value = wanted == "on" ? 1.0 : 0.0;
        return true;
    }
    if (unit == Unit::Key && min < 0.0 && wanted == "automatic") {
        value = -1.0;
        return true;
    }
    if (unit == Unit::Key && !wanted.empty() && wanted[0] >= 'a' && wanted[0] <= 'g') {
        constexpr int kWhite[] = {9, 11, 0, 2, 4, 5, 7};
        int number = kWhite[wanted[0] - 'a'];
        size_t at = 1;
        for (; at < wanted.size() && (wanted[at] == '#' || wanted[at] == 'b'); ++at)
            number += wanted[at] == '#' ? 1 : -1;
        int octave = 0;
        std::istringstream rest(wanted.substr(at));
        if (!(rest >> octave)) return false;
        value = clamp(number + 12.0 * (octave + 1));
        return true;
    }
    if (wanted.rfind("-inf", 0) == 0) {
        value = min;
        return unit == Unit::Decibel;
    }
    std::istringstream in(wanted);
    in.imbue(std::locale::classic());
    double number = 0.0;
    if (!(in >> number)) return false;
    std::string suffix;
    in >> suffix;
    if (unit == Unit::Hertz && !suffix.empty() && suffix[0] == 'k') number *= 1000.0;
    if (unit == Unit::Milliseconds && suffix == "s") number *= 1000.0;
    value = clamp(number);
    return true;
}

ParamInfo decibels(uint32_t id, const char* key, const char* name, double min, double max, double def) {
    return make(id, key, name, min, max, def, Unit::Decibel, Scale::Linear);
}
ParamInfo level(uint32_t id, const char* key, const char* name, double min, double max, double def) {
    ParamInfo p = decibels(id, key, name, min, max, def);
    p.minIsSilence = true;
    return p;
}
ParamInfo hertz(uint32_t id, const char* key, const char* name, double min, double max, double def) {
    return make(id, key, name, min, max, def, Unit::Hertz, Scale::Log);
}
ParamInfo milliseconds(uint32_t id, const char* key, const char* name, double min, double max, double def) {
    return make(id, key, name, min, max, def, Unit::Milliseconds, min > 0.0 ? Scale::Log : Scale::Linear);
}
ParamInfo percent(uint32_t id, const char* key, const char* name, double min, double max, double def) {
    return make(id, key, name, min, max, def, Unit::Percent, Scale::Linear);
}
ParamInfo linear(uint32_t id, const char* key, const char* name, double min, double max, double def, Unit unit) {
    return make(id, key, name, min, max, def, unit, Scale::Linear);
}
ParamInfo logarithmic(uint32_t id, const char* key, const char* name, double min, double max, double def, Unit unit) {
    return make(id, key, name, min, max, def, unit, Scale::Log);
}
ParamInfo toggle(uint32_t id, const char* key, const char* name, bool def) {
    return make(id, key, name, 0.0, 1.0, def ? 1.0 : 0.0, Unit::None, Scale::Stepped);
}
ParamInfo choice(uint32_t id, const char* key, const char* name, std::vector<std::string> choices, int def) {
    ParamInfo p = make(id, key, name, 0.0, static_cast<double>(choices.size()) - 1.0, def, Unit::None, Scale::Stepped);
    p.choices = std::move(choices);
    return p;
}
ParamInfo integer(uint32_t id, const char* key, const char* name, int min, int max, int def, Unit unit) {
    return make(id, key, name, min, max, def, unit, Scale::Stepped);
}
ParamInfo keyNumber(uint32_t id, const char* key, const char* name, int def) {
    return integer(id, key, name, 0, 127, def, Unit::Key);
}
std::string keyName(int key) {
    constexpr const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return kNames[key % 12] + std::to_string(key / 12 - 1);
}
ParamInfo onPage(const std::string& page, ParamInfo param) {
    param.page = page;
    return param;
}

ParamStore::ParamStore(std::vector<ParamInfo> infos)
    : infos_(std::move(infos)), values_(new std::atomic<double>[infos_.size()]) {
    for (size_t i = 0; i < infos_.size(); ++i) byId_[infos_[i].id] = i;
    resetToDefaults();
}

int ParamStore::indexOf(uint32_t id) const {
    const auto it = byId_.find(id);
    return it == byId_.end() ? -1 : static_cast<int>(it->second);
}

int ParamStore::indexOf(const std::string& key) const {
    for (size_t i = 0; i < infos_.size(); ++i)
        if (infos_[i].key == key) return static_cast<int>(i);
    return -1;
}

double ParamStore::get(uint32_t id) const {
    const int index = indexOf(id);
    return index < 0 ? 0.0 : values_[static_cast<size_t>(index)].load(std::memory_order_relaxed);
}

float ParamStore::gain(uint32_t id) const {
    const int index = indexOf(id);
    if (index < 0) return 1.0f;
    const double value = get(id);
    const ParamInfo& p = infos_[static_cast<size_t>(index)];
    if (p.isSilence(value)) return 0.0f;
    return static_cast<float>(std::pow(10.0, value / 20.0));
}

void ParamStore::set(uint32_t id, double value) {
    const int index = indexOf(id);
    if (index < 0) return;
    const auto i = static_cast<size_t>(index);
    values_[i].store(infos_[i].clamp(value), std::memory_order_relaxed);
}

void ParamStore::resetToDefaults() {
    for (size_t i = 0; i < infos_.size(); ++i) values_[i].store(infos_[i].def, std::memory_order_relaxed);
}

void ParamStore::setText(const std::string& key, const std::string& value) {
    const std::lock_guard<std::mutex> lock(textMutex_);
    text_[key] = value;
    textRevision_.fetch_add(1, std::memory_order_release);
}

std::string ParamStore::text(const std::string& key) const {
    const std::lock_guard<std::mutex> lock(textMutex_);
    const auto it = text_.find(key);
    return it == text_.end() ? std::string() : it->second;
}

// The session format is deliberately plain text: one "param <key> <value>" or "text <key> <value>" per line.
std::string ParamStore::serialize() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << kStateHeader << '\n' << std::setprecision(17);
    for (size_t i = 0; i < infos_.size(); ++i)
        out << "param " << infos_[i].key << ' ' << values_[i].load(std::memory_order_relaxed) << '\n';
    const std::lock_guard<std::mutex> lock(textMutex_);
    for (const auto& [key, value] : text_)
        if (value.find('\n') == std::string::npos) out << "text " << key << ' ' << value << '\n';
    return out.str();
}

bool ParamStore::deserialize(const std::string& data) {
    std::istringstream in(data);
    std::string line;
    if (!std::getline(in, line) || line != kStateHeader) return false;

    // Anything missing keeps its default, anything unknown is ignored, so old and new versions can share sessions.
    resetToDefaults();
    std::map<std::string, std::string> newText;
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        fields.imbue(std::locale::classic());
        std::string kind, key;
        fields >> kind >> key;
        if (kind == "param") {
            double value = 0.0;
            const int index = indexOf(key);
            if (index >= 0 && (fields >> value)) set(infos_[static_cast<size_t>(index)].id, value);
        } else if (kind == "text") {
            std::string value;
            std::getline(fields >> std::ws, value);
            newText[key] = value;
        }
    }
    const std::lock_guard<std::mutex> lock(textMutex_);
    text_ = std::move(newText);
    textRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

}  // namespace bsp
