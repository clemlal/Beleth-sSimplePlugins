// SPDX-License-Identifier: MIT
// A small anti-aliased software canvas. No GPU, no platform API, so the UI looks the same everywhere.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace bsp {

struct Point {
    float x = 0, y = 0;
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float centerX() const { return x + w * 0.5f; }
    float centerY() const { return y + h * 0.5f; }
    bool contains(Point p) const { return p.x >= x && p.x < right() && p.y >= y && p.y < bottom(); }
    Rect inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
};

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    static constexpr Color hex(uint32_t rgb, float alpha = 1.0f) {
        return {static_cast<float>((rgb >> 16) & 255) / 255.0f, static_cast<float>((rgb >> 8) & 255) / 255.0f,
                static_cast<float>(rgb & 255) / 255.0f, alpha};
    }
    constexpr Color withAlpha(float alpha) const { return {r, g, b, alpha}; }
};

enum class Align { Left, Center, Right };

class Canvas {
public:
    // Size in physical pixels; every drawing call uses logical units multiplied by scale.
    void resize(int width, int height, float scale);
    int width() const { return width_; }
    int height() const { return height_; }
    // 0xAARRGGBB words, rows from top to bottom.
    const uint32_t* pixels() const { return pixels_.data(); }

    void clear(Color color);
    void fillRect(Rect rect, Color color, float radius = 0.0f);
    void strokeRect(Rect rect, Color color, float lineWidth, float radius = 0.0f);
    void circle(Point center, float radius, Color color);
    void line(Point a, Point b, Color color, float lineWidth = 1.0f);
    void polyline(const std::vector<Point>& points, Color color, float lineWidth);
    // Fills between a curve (points sorted by x) and a horizontal base line.
    void fillToBase(const std::vector<Point>& points, float baseY, Color color);
    // y is the vertical centre of the text.
    void text(float x, float y, const std::string& utf8, float size, Color color, Align align = Align::Left,
              bool bold = false);
    float textWidth(const std::string& utf8, float size, bool bold = false);
    // The text, shortened with an ellipsis when it is wider than the given width.
    std::string fitted(std::string utf8, float size, float width);
    // Limits all drawing to a rectangle until popClip. One level is enough for us.
    void pushClip(Rect rect);
    void popClip();

private:
    struct Glyph {
        int width = 0, height = 0, left = 0, top = 0;
        float advance = 0;
        std::vector<uint8_t> coverage;
    };
    const Glyph& glyph(int codepoint, float pixelSize, bool bold);
    void blend(int x, int y, Color color, float coverage);

    int width_ = 0, height_ = 0;
    int clipLeft_ = 0, clipTop_ = 0, clipRight_ = 0, clipBottom_ = 0;
    float scale_ = 1.0f;
    std::vector<uint32_t> pixels_;
    std::vector<float> mask_;
    std::map<std::tuple<int, int, bool>, Glyph> glyphs_;
};

}  // namespace bsp
