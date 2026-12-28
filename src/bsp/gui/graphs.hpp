// SPDX-License-Identifier: MIT
// Graphs shared by several plugins.
#pragma once

#include <array>
#include <functional>

#include "bsp/gui/editor.hpp"

namespace bsp {

// Maps decibels to a vertical position and draws the matching grid.
struct DbScale {
    float top = 6.0f, bottom = -60.0f;
    float y(Rect area, float db) const {
        const float t = (top - std::min(top, std::max(bottom, db))) / (top - bottom);
        return area.y + t * area.h;
    }
    void grid(Canvas& canvas, Rect area, float step) const;
};

// Seven octaves of piano keys. Grey keys are played, blue ones are sent on.
class KeyboardGraph final : public Graph {
public:
    float height() const override { return 66.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override;
    bool tick(GraphContext& context) override;

private:
    std::array<uint64_t, 4> shown_{};
};

// Horizontal bars: one per telemetry meter, linear gain in, dB on screen.
class LevelGraph final : public Graph {
public:
    explicit LevelGraph(std::vector<std::pair<std::string, size_t>> bars) : bars_(std::move(bars)) {}
    float height() const override { return 18.0f + 20.0f * static_cast<float>(bars_.size()); }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override;
    bool tick(GraphContext& context) override;

private:
    std::vector<std::pair<std::string, size_t>> bars_;
    float last_ = -1.0f;
};

// Scrolling input level with the gain reduction hanging from the top, and an optional threshold line.
// Reads meter 0 (detector level, dB) and meter 1 (gain change, dB). With a gain range, the gain change is drawn around
// the middle, for effects that also turn up. For audio to MIDI, meter 1 counts notes instead and each one is marked.
class HistoryGraph final : public Graph {
public:
    struct Notes {};
    explicit HistoryGraph(int thresholdParam, float gainRange = 0.0f)
        : thresholdParam_(thresholdParam), gainRange_(gainRange) {}
    HistoryGraph(int thresholdParam, Notes) : thresholdParam_(thresholdParam), countsNotes_(true) {}
    void paint(Canvas& canvas, Rect area, GraphContext& context) override;
    bool tick(GraphContext& context) override;

private:
    static constexpr size_t kLength = 240;
    int thresholdParam_;
    float gainRange_ = 0.0f, count_ = 0.0f;
    bool countsNotes_ = false;
    std::array<float, kLength> level_ = filled(-120.0f), gain_ = filled(0.0f);
    size_t position_ = 0;
    size_t idle_ = kLength;

    static std::array<float, kLength> filled(float value) {
        std::array<float, kLength> a{};
        a.fill(value);
        return a;
    }
};

// Logarithmic frequency axis, 20 Hz to 20 kHz.
struct FrequencyScale {
    static float x(Rect area, double hz);
    static double hz(Rect area, float x);
    static void grid(Canvas& canvas, Rect area);
};

}  // namespace bsp
