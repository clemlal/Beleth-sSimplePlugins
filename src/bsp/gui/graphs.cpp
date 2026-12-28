// SPDX-License-Identifier: MIT
#include "bsp/gui/graphs.hpp"

#include <algorithm>
#include <cmath>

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
    gain_[position_] = context.telemetry.meter(1);
    // Stop repainting once a silent graph has scrolled completely clear.
    idle_ = level_[position_] > -90.0f || gain_[position_] < -0.05f ? 0 : idle_ + 1;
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
        gain.push_back({x, scale.y(area, gain_[slot])});
    }
    canvas.fillToBase(level, area.bottom(), theme::level.withAlpha(0.35f));
    canvas.polyline(level, theme::level, 1.0f);
    canvas.polyline(gain, theme::accent, 1.5f);
    if (thresholdParam_ >= 0) {
        const float y = scale.y(area, context.params.getf(static_cast<uint32_t>(thresholdParam_)));
        for (float x = area.x; x < area.right(); x += 8.0f) canvas.fillRect({x, y - 0.5f, 4.0f, 1.0f}, theme::warning);
    }
    canvas.text(area.x + 8.0f, area.bottom() - 10.0f, "Level", 10.0f, theme::muted);
    canvas.text(area.x + 42.0f, area.bottom() - 10.0f, "Gain change", 10.0f, theme::accent);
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
