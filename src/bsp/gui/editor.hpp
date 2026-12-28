// SPDX-License-Identifier: MIT
// Builds a complete plugin window from its parameter table, plus an optional graph on top.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "bsp/core/plugin.hpp"
#include "bsp/gui/window.hpp"

namespace bsp {

// Neutral greys and a single accent, which only marks what is active or changing the sound.
namespace theme {
constexpr Color background = Color::hex(0xEBEBE9);
constexpr Color panel = Color::hex(0xF9F9F8);
constexpr Color track = Color::hex(0xCFCFCC);
constexpr Color grid = Color::hex(0xE4E4E2);
constexpr Color text = Color::hex(0x242424);
constexpr Color muted = Color::hex(0x6B6B69);
constexpr Color level = Color::hex(0x9B9B98);
constexpr Color accent = Color::hex(0x1F7A72);
constexpr Color warning = Color::hex(0xC2492B);
}  // namespace theme

// How the UI changes parameters. The CLAP adapter implements it so the host can record automation and undo.
class EditSink {
public:
    virtual ~EditSink() = default;
    virtual void beginEdit(uint32_t id) = 0;
    virtual void changeParam(uint32_t id, double value) = 0;
    virtual void endEdit(uint32_t id) = 0;
    virtual void fileChosen(const std::string& path) = 0;
};

struct GraphContext {
    ParamStore& params;
    Telemetry& telemetry;
    EditSink& edits;
    int& page;  // Selected tab, so a graph can follow it or change it.
};

class Graph {
public:
    virtual ~Graph() = default;
    virtual float height() const { return 150.0f; }
    virtual void paint(Canvas& canvas, Rect area, GraphContext& context) = 0;
    virtual void pointerDown(const Pointer&, Rect, GraphContext&) {}
    virtual void pointerDrag(const Pointer&, Rect, GraphContext&) {}
    virtual void pointerUp(GraphContext&) {}
    virtual void wheel(const Pointer&, float, Rect, GraphContext&) {}
    // Called on every tick. Returns true to keep the graph moving.
    virtual bool tick(GraphContext&) { return false; }
};

class Editor final : public WindowClient {
public:
    Editor(const PluginInfo& info, ParamStore& params, Telemetry& telemetry, EditSink& edits);

    int width() const { return width_; }
    int height() const { return height_; }
    void setPage(int page) { page_ = page; }
    void attach(Window* window) { window_ = window; }

    void paint(Canvas& canvas) override;
    void pointerDown(const Pointer& pointer) override;
    void pointerDrag(const Pointer& pointer) override;
    void pointerUp() override;
    void wheel(const Pointer& pointer, float steps) override;
    bool tick() override;

private:
    struct Row {
        size_t param;
        Rect rect;
    };
    std::vector<Row> visibleRows() const;
    const Row* rowAt(const std::vector<Row>& rows, Point point) const;
    Rect controlRect(const Row& row) const;
    Rect graphRect() const;
    Rect tabRect(size_t index) const;
    Rect fileRect() const;
    float rowsTop() const;
    size_t rowsOnPage(const std::string& page) const;
    bool hasDivider() const { return !pages_.empty() && rowsOnPage("") > 0; }
    GraphContext context() { return {params_, telemetry_, edits_, page_}; }
    void editOnce(const ParamInfo& p, double value);
    void paintRow(Canvas& canvas, const Row& row);
    void paintHeader(Canvas& canvas);

    const PluginInfo& info_;
    ParamStore& params_;
    Telemetry& telemetry_;
    EditSink& edits_;
    std::unique_ptr<Graph> graph_;
    Window* window_ = nullptr;

    std::vector<std::string> pages_;
    int page_ = 0;
    int width_ = 0, height_ = 0;

    enum class Drag { None, Param, Graph };
    Drag drag_ = Drag::None;
    size_t dragParam_ = 0;
    float dragLastX_ = 0.0f;
    double dragNormalized_ = 0.0;

    std::vector<double> lastValues_;
    int lastPage_ = -1;
    std::string lastFile_;
};

}  // namespace bsp
