// SPDX-License-Identifier: MIT
#include "bsp/gui/canvas.hpp"

#include <algorithm>
#include <cmath>

#include "bsp/gui/fonts.hpp"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace bsp {

namespace {

const stbtt_fontinfo& font(bool bold) {
    static const std::vector<stbtt_fontinfo> fonts = [] {
        std::vector<stbtt_fontinfo> result(2);
        stbtt_InitFont(&result[0], fonts::regular(), 0);
        stbtt_InitFont(&result[1], fonts::semiBold(), 0);
        return result;
    }();
    return fonts[bold ? 1 : 0];
}

std::vector<int> decodeUtf8(const std::string& text) {
    std::vector<int> result;
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        const int extra = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        int code = extra == 0 ? c : c & (0x3F >> extra);
        for (int k = 1; k <= extra && i + static_cast<size_t>(k) < text.size(); ++k)
            code = (code << 6) | (static_cast<unsigned char>(text[i + static_cast<size_t>(k)]) & 0x3F);
        result.push_back(code);
        i += static_cast<size_t>(extra) + 1;
    }
    return result;
}

uint32_t pack(Color c) {
    const auto channel = [](float v) {
        return static_cast<uint32_t>(std::min(1.0f, std::max(0.0f, v)) * 255.0f + 0.5f);
    };
    return 0xFF000000u | (channel(c.r) << 16) | (channel(c.g) << 8) | channel(c.b);
}

// Signed distance to a rounded rectangle centred on the origin.
float roundedDistance(float px, float py, float halfW, float halfH, float radius) {
    const float qx = std::fabs(px) - halfW + radius;
    const float qy = std::fabs(py) - halfH + radius;
    const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
    return outside + std::min(std::max(qx, qy), 0.0f) - radius;
}

float saturate(float v) { return std::min(1.0f, std::max(0.0f, v)); }

}  // namespace

void Canvas::resize(int width, int height, float scale) {
    width_ = std::max(1, width);
    height_ = std::max(1, height);
    scale_ = scale;
    pixels_.assign(static_cast<size_t>(width_) * static_cast<size_t>(height_), 0xFF000000u);
    popClip();
}

void Canvas::pushClip(Rect rect) {
    clipLeft_ = std::max(0, static_cast<int>(std::lround(rect.x * scale_)));
    clipTop_ = std::max(0, static_cast<int>(std::lround(rect.y * scale_)));
    clipRight_ = std::min(width_, static_cast<int>(std::lround(rect.right() * scale_)));
    clipBottom_ = std::min(height_, static_cast<int>(std::lround(rect.bottom() * scale_)));
}

void Canvas::popClip() {
    clipLeft_ = clipTop_ = 0;
    clipRight_ = width_;
    clipBottom_ = height_;
}

void Canvas::clear(Color color) { std::fill(pixels_.begin(), pixels_.end(), pack(color)); }

void Canvas::blend(int x, int y, Color color, float coverage) {
    if (x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
    const int alpha = static_cast<int>(color.a * coverage * 256.0f + 0.5f);
    if (alpha <= 0) return;
    uint32_t& pixel = pixels_[static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)];
    const uint32_t source = pack(color);
    if (alpha >= 256) {
        pixel = source;
        return;
    }
    uint32_t result = 0xFF000000u;
    for (int shift = 0; shift <= 16; shift += 8) {
        const int from = static_cast<int>((pixel >> shift) & 255u);
        const int to = static_cast<int>((source >> shift) & 255u);
        result |= static_cast<uint32_t>(from + (((to - from) * alpha) >> 8)) << shift;
    }
    pixel = result;
}

void Canvas::fillRect(Rect rect, Color color, float radius) {
    const float x = rect.x * scale_, y = rect.y * scale_, w = rect.w * scale_, h = rect.h * scale_;
    if (w <= 0.0f || h <= 0.0f) return;
    const float r = std::min(radius * scale_, 0.5f * std::min(w, h));
    const int x0 = std::max(0, static_cast<int>(std::floor(x))),
              x1 = std::min(width_, static_cast<int>(std::ceil(x + w)));
    const int y0 = std::max(0, static_cast<int>(std::floor(y))),
              y1 = std::min(height_, static_cast<int>(std::ceil(y + h)));
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            const float cx = static_cast<float>(px) + 0.5f - (x + w * 0.5f);
            const float cy = static_cast<float>(py) + 0.5f - (y + h * 0.5f);
            blend(px, py, color, saturate(0.5f - roundedDistance(cx, cy, w * 0.5f, h * 0.5f, r)));
        }
    }
}

void Canvas::strokeRect(Rect rect, Color color, float lineWidth, float radius) {
    const float x = rect.x * scale_, y = rect.y * scale_, w = rect.w * scale_, h = rect.h * scale_;
    const float r = std::min(radius * scale_, 0.5f * std::min(w, h)), line = lineWidth * scale_;
    const int x0 = static_cast<int>(std::floor(x)), x1 = static_cast<int>(std::ceil(x + w));
    const int y0 = static_cast<int>(std::floor(y)), y1 = static_cast<int>(std::ceil(y + h));
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            const float cx = static_cast<float>(px) + 0.5f - (x + w * 0.5f);
            const float cy = static_cast<float>(py) + 0.5f - (y + h * 0.5f);
            const float d = roundedDistance(cx, cy, w * 0.5f, h * 0.5f, r);
            blend(px, py, color, saturate(0.5f - d) * saturate(d + line + 0.5f));
        }
    }
}

void Canvas::circle(Point center, float radius, Color color) {
    fillRect({center.x - radius, center.y - radius, radius * 2, radius * 2}, color, radius);
}

void Canvas::line(Point a, Point b, Color color, float lineWidth) { polyline({a, b}, color, lineWidth); }

void Canvas::polyline(const std::vector<Point>& points, Color color, float lineWidth) {
    if (points.size() < 2) return;
    const float half = lineWidth * scale_ * 0.5f;
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const Point& p : points) {
        minX = std::min(minX, p.x * scale_);
        maxX = std::max(maxX, p.x * scale_);
        minY = std::min(minY, p.y * scale_);
        maxY = std::max(maxY, p.y * scale_);
    }
    const int x0 = std::max(0, static_cast<int>(minX - half - 1)),
              x1 = std::min(width_, static_cast<int>(maxX + half + 2));
    const int y0 = std::max(0, static_cast<int>(minY - half - 1)),
              y1 = std::min(height_, static_cast<int>(maxY + half + 2));
    if (x1 <= x0 || y1 <= y0) return;

    // Collect the strongest coverage first so overlapping segments do not darken their joints.
    const auto stride = static_cast<size_t>(x1 - x0);
    mask_.assign(stride * static_cast<size_t>(y1 - y0), 0.0f);
    for (size_t i = 1; i < points.size(); ++i) {
        const float ax = points[i - 1].x * scale_, ay = points[i - 1].y * scale_;
        const float dx = points[i].x * scale_ - ax, dy = points[i].y * scale_ - ay;
        const float lengthSquared = std::max(1e-9f, dx * dx + dy * dy);
        const int sx0 = std::max(x0, static_cast<int>(std::min(ax, ax + dx) - half - 1));
        const int sx1 = std::min(x1, static_cast<int>(std::max(ax, ax + dx) + half + 2));
        const int sy0 = std::max(y0, static_cast<int>(std::min(ay, ay + dy) - half - 1));
        const int sy1 = std::min(y1, static_cast<int>(std::max(ay, ay + dy) + half + 2));
        for (int py = sy0; py < sy1; ++py) {
            for (int px = sx0; px < sx1; ++px) {
                const float rx = static_cast<float>(px) + 0.5f - ax, ry = static_cast<float>(py) + 0.5f - ay;
                const float t = saturate((rx * dx + ry * dy) / lengthSquared);
                const float distance = std::hypot(rx - t * dx, ry - t * dy);
                float& m = mask_[static_cast<size_t>(py - y0) * stride + static_cast<size_t>(px - x0)];
                m = std::max(m, saturate(half + 0.5f - distance));
            }
        }
    }
    for (int py = y0; py < y1; ++py)
        for (int px = x0; px < x1; ++px) {
            const float m = mask_[static_cast<size_t>(py - y0) * stride + static_cast<size_t>(px - x0)];
            if (m > 0.0f) blend(px, py, color, m);
        }
}

void Canvas::fillToBase(const std::vector<Point>& points, float baseY, Color color) {
    if (points.size() < 2) return;
    const float base = baseY * scale_;
    size_t segment = 1;
    const int x0 = std::max(0, static_cast<int>(points.front().x * scale_));
    const int x1 = std::min(width_, static_cast<int>(points.back().x * scale_));
    for (int px = x0; px < x1; ++px) {
        const float x = (static_cast<float>(px) + 0.5f) / scale_;
        while (segment + 1 < points.size() && points[segment].x < x) ++segment;
        const Point a = points[segment - 1], b = points[segment];
        const float t = b.x > a.x ? saturate((x - a.x) / (b.x - a.x)) : 0.0f;
        const float y = (a.y + t * (b.y - a.y)) * scale_;
        const float top = std::min(y, base), bottom = std::max(y, base);
        for (int py = std::max(0, static_cast<int>(top)); py < std::min(height_, static_cast<int>(bottom) + 1); ++py) {
            const auto row = static_cast<float>(py);
            blend(px, py, color, saturate(std::min(bottom, row + 1.0f) - std::max(top, row)));
        }
    }
}

const Canvas::Glyph& Canvas::glyph(int codepoint, float pixelSize, bool bold) {
    const auto key = std::make_tuple(codepoint, static_cast<int>(pixelSize * 4.0f + 0.5f), bold);
    const auto found = glyphs_.find(key);
    if (found != glyphs_.end()) return found->second;

    const stbtt_fontinfo& info = font(bold);
    const float fontScale = stbtt_ScaleForMappingEmToPixels(&info, pixelSize);
    Glyph g;
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(&info, codepoint, &advance, &bearing);
    g.advance = static_cast<float>(advance) * fontScale;
    if (unsigned char* bitmap =
            stbtt_GetCodepointBitmap(&info, fontScale, fontScale, codepoint, &g.width, &g.height, &g.left, &g.top)) {
        g.coverage.assign(bitmap, bitmap + g.width * g.height);
        stbtt_FreeBitmap(bitmap, nullptr);
    }
    return glyphs_.emplace(key, std::move(g)).first->second;
}

float Canvas::textWidth(const std::string& utf8, float size, bool bold) {
    float width = 0.0f;
    for (const int code : decodeUtf8(utf8)) width += glyph(code, size * scale_, bold).advance;
    return width / scale_;
}

std::string Canvas::fitted(std::string utf8, float size, float width) {
    if (textWidth(utf8, size) <= width) return utf8;
    const std::string ellipsis = "\xE2\x80\xA6";
    while (!utf8.empty() && textWidth(utf8 + ellipsis, size) > width) {
        // Remove one whole character, never half of one.
        while (utf8.size() > 1 && (static_cast<unsigned char>(utf8.back()) & 0xC0) == 0x80) utf8.pop_back();
        utf8.pop_back();
    }
    return utf8 + ellipsis;
}

void Canvas::text(float x, float y, const std::string& utf8, float size, Color color, Align align, bool bold) {
    if (align != Align::Left) x -= textWidth(utf8, size, bold) * (align == Align::Center ? 0.5f : 1.0f);
    float penX = x * scale_;
    // Centre on the height of capital letters, which is what the eye lines up.
    const float baseline = std::round(y * scale_ + size * scale_ * 0.36f);
    for (const int code : decodeUtf8(utf8)) {
        const Glyph& g = glyph(code, size * scale_, bold);
        const int gx = static_cast<int>(std::lround(penX)) + g.left, gy = static_cast<int>(baseline) + g.top;
        for (int row = 0; row < g.height; ++row)
            for (int column = 0; column < g.width; ++column) {
                const uint8_t c = g.coverage[static_cast<size_t>(row * g.width + column)];
                if (c != 0) blend(gx + column, gy + row, color, static_cast<float>(c) / 255.0f);
            }
        penX += g.advance;
    }
}

}  // namespace bsp
