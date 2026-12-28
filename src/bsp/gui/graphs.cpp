// SPDX-License-Identifier: MIT
#include "bsp/gui/graphs.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "bsp/dsp/math.hpp"

namespace bsp {

void DbScale::grid(Canvas& canvas, Rect area, float step) const {
    for (float db = std::floor(top / step) * step; db > bottom; db -= step) {
        const float lineY = y(area, db);
        if (lineY - area.y < 5.0f) continue;
        canvas.fillRect({area.x, lineY - 0.5f, area.w, 1.0f}, theme::grid);
        canvas.text(area.right() - 5.0f, lineY - 6.0f, std::to_string(static_cast<int>(db)), 9.0f, theme::muted,
                    Align::Right);
    }
}

void KeyboardGraph::paint(Canvas& canvas, Rect area, GraphContext& context) {
    constexpr int kFirst = 24, kWhiteKeys = 50;  // C1 to C8.
    constexpr int kWhite[] = {0, 2, 4, 5, 7, 9, 11};
    const Rect labels = {area.x, area.bottom() - 13.0f, area.w, 13.0f};
    const Rect keys = {area.x, area.y, area.w, area.h - labels.h};
    const float w = area.w / static_cast<float>(kWhiteKeys);
    canvas.fillRect(labels, theme::background);
    const auto paintKey = [&](int key, Rect shape, Color idle) {
        const bool in = context.telemetry.key(Telemetry::Input, key),
                   out = context.telemetry.key(Telemetry::Output, key);
        canvas.fillRect(shape, out ? theme::accent : in ? theme::level : idle);
        // Played and sent at the same time: the end of the key stays grey.
        if (in && out) canvas.fillRect({shape.x, shape.bottom() - 6.0f, shape.w, 6.0f}, theme::level);
    };
    for (int i = 0; i < kWhiteKeys; ++i) {
        const int key = kFirst + 12 * (i / 7) + kWhite[i % 7];
        const float x = area.x + w * static_cast<float>(i);
        paintKey(key, {x, keys.y, w, keys.h}, theme::panel);
        if (i > 0) canvas.fillRect({x - 0.5f, keys.y, 1.0f, keys.h}, theme::track);
        if (i % 7 == 0 && i + 1 < kWhiteKeys)
            canvas.text(x + 1.0f, labels.centerY() + 1.0f, keyName(key), 8.5f, theme::muted);
    }
    for (int i = 0; i < kWhiteKeys - 1; ++i)
        if (i % 7 != 2 && i % 7 != 6)
            paintKey(kFirst + 12 * (i / 7) + kWhite[i % 7] + 1,
                     {area.x + w * (static_cast<float>(i) + 0.68f), keys.y, w * 0.64f, keys.h * 0.6f}, theme::muted);
    canvas.fillRect({keys.x, keys.bottom() - 0.5f, keys.w, 1.0f}, theme::track);
}

bool KeyboardGraph::tick(GraphContext& context) {
    std::array<uint64_t, 4> bits{};
    for (size_t i = 0; i < bits.size(); ++i) bits[i] = context.telemetry.keyBits(i);
    return std::exchange(shown_, bits) != bits;
}

void LevelGraph::paint(Canvas& canvas, Rect area, GraphContext& context) {
    constexpr float kFloor = -60.0f, kTop = 6.0f;
    const Rect bars = {area.x + 44.0f, area.y + 6.0f, area.w - 100.0f, area.h - 18.0f};
    const auto x = [&](float db) {
        return bars.x + (std::clamp(db, kFloor, kTop) - kFloor) / (kTop - kFloor) * bars.w;
    };
    for (size_t i = 0; i < bars_.size(); ++i) {
        const float middle = bars.y + 10.0f + 20.0f * static_cast<float>(i);
        const float db = gainToDb(context.telemetry.meter(bars_[i].second));
        canvas.text(area.x + 10.0f, middle, bars_[i].first, 11.5f, theme::muted);
        canvas.fillRect({bars.x, middle - 5.0f, bars.w, 10.0f}, theme::grid);
        canvas.fillRect({bars.x, middle - 5.0f, x(db) - bars.x, 10.0f}, db > 0.0f ? theme::warning : theme::level);
        ParamInfo readout;
        readout.unit = Unit::Decibel;
        readout.min = kFloor;
        readout.max = 200.0;
        readout.minIsSilence = true;
        canvas.text(area.right() - 8.0f, middle, readout.format(db), 11.0f, theme::text, Align::Right);
    }
    for (const float db : {-48.0f, -36.0f, -24.0f, -12.0f, 0.0f}) {
        canvas.fillRect({x(db) - 0.5f, bars.y, 1.0f, bars.h}, theme::panel);
        canvas.text(x(db), area.bottom() - 7.0f, std::to_string(static_cast<int>(db)), 9.0f, theme::muted,
                    Align::Center);
    }
}

bool LevelGraph::tick(GraphContext& context) {
    float sum = 0.0f;
    for (const auto& bar : bars_) sum += std::max(context.telemetry.meter(bar.second), 0.0005f);
    const bool changed = std::fabs(sum - last_) > 1e-5f;
    last_ = sum;
    return changed;
}

bool HistoryGraph::tick(GraphContext& context) {
    level_[position_] = context.telemetry.meter(0);
    const float second = context.telemetry.meter(1);
    gain_[position_] = !countsNotes_ ? second : second != count_ ? 1.0f : 0.0f;
    count_ = second;
    // Stop repainting once a silent graph has scrolled completely clear.
    idle_ = level_[position_] > -90.0f || std::fabs(gain_[position_]) > 0.05f ? 0 : idle_ + 1;
    position_ = (position_ + 1) % kLength;
    return idle_ <= kLength;
}

void HistoryGraph::paint(Canvas& canvas, Rect area, GraphContext& context) {
    const DbScale scale;
    scale.grid(canvas, area, 12.0f);
    area.w -= 28.0f;  // Keep the curves clear of the scale.
    std::vector<Point> level, gain;
    for (size_t i = 0; i < kLength; ++i) {
        const size_t slot = (position_ + i) % kLength;
        const float x = area.x + area.w * static_cast<float>(i) / static_cast<float>(kLength - 1);
        level.push_back({x, scale.y(area, level_[slot])});
        gain.push_back({x, gainRange_ > 0.0f ? area.centerY() - 0.5f * area.h * gain_[slot] / gainRange_
                                             : scale.y(area, gain_[slot])});
    }
    canvas.fillToBase(level, area.bottom(), theme::level.withAlpha(0.35f));
    canvas.polyline(level, theme::level, 1.0f);
    if (countsNotes_) {
        for (size_t i = 0; i < kLength; ++i)
            if (gain_[(position_ + i) % kLength] > 0.0f)
                canvas.fillRect({gain[i].x - 1.0f, area.y, 2.0f, area.h}, theme::accent);
    } else {
        canvas.polyline(gain, theme::accent, 1.5f);
    }
    if (thresholdParam_ >= 0) {
        const float y = scale.y(area, context.params.getf(static_cast<uint32_t>(thresholdParam_)));
        for (float x = area.x; x < area.right(); x += 8.0f) canvas.fillRect({x, y - 0.5f, 4.0f, 1.0f}, theme::warning);
    }
    canvas.text(area.x + 8.0f, area.bottom() - 10.0f, "Level", 10.0f, theme::muted);
    canvas.text(area.x + 42.0f, area.bottom() - 10.0f, countsNotes_ ? "Notes" : "Gain change", 10.0f, theme::accent);
}

float FrequencyScale::x(Rect area, double hz) {
    return area.x + area.w * static_cast<float>(std::log(std::max(1.0, hz) / 20.0) / std::log(1000.0));
}

double FrequencyScale::hz(Rect area, float x) {
    return 20.0 * std::pow(1000.0, std::clamp(static_cast<double>((x - area.x) / area.w), 0.0, 1.0));
}

void FrequencyScale::grid(Canvas& canvas, Rect area) {
    const std::pair<double, const char*> marks[] = {{50, "50"},   {100, "100"}, {200, "200"}, {500, "500"},
                                                    {1000, "1k"}, {2000, "2k"}, {5000, "5k"}, {10000, "10k"}};
    for (const auto& [hz, label] : marks) {
        const float lineX = x(area, hz);
        canvas.fillRect({lineX - 0.5f, area.y, 1.0f, area.h}, theme::grid);
        canvas.text(lineX + 3.0f, area.bottom() - 7.0f, label, 9.0f, theme::muted);
    }
}

}  // namespace bsp
