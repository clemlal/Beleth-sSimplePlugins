// SPDX-License-Identifier: MIT
#include "bsp/gui/editor.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bsp {

namespace {
constexpr float kMargin = 12.0f;
constexpr float kHeader = 28.0f;
constexpr float kRow = 23.0f;
constexpr float kTabs = 27.0f;
constexpr float kFile = 30.0f;
constexpr float kDivider = 13.0f;  // Between the controls of a tab and the shared ones.
constexpr float kLabel = 96.0f;
constexpr float kValue = 66.0f;
constexpr float kColumnGap = 22.0f;
constexpr size_t kMaxSegments = 4;
constexpr float kSave = 42.0f;
constexpr float kArrow = 22.0f;  // Width of the parts of a box that step to the previous or next entry.
constexpr const char* kPrevious = "\xE2\x80\xB9";
constexpr const char* kNext = "\xE2\x80\xBA";

// -1 and 1 on the arrows, 0 between them.
int arrowAt(Rect box, float x) { return x < box.x + kArrow ? -1 : x >= box.right() - kArrow ? 1 : 0; }

bool usesSegments(const ParamInfo& p) {
    if (p.choices.empty() || p.choices.size() > kMaxSegments) return false;
    size_t letters = 0;
    for (const std::string& c : p.choices) letters += c.size();
    return letters <= 26;
}
}  // namespace

Editor::Editor(const PluginInfo& info, ParamStore& params, Telemetry& telemetry, PresetBank& presets, EditSink& edits)
    : info_(info), params_(params), telemetry_(telemetry), presets_(presets), edits_(edits) {
    presets_.refresh();
    if (info_.createGraph) graph_ = info_.createGraph();
    for (const ParamInfo& p : params_.infos())
        if (!p.page.empty() && std::find(pages_.begin(), pages_.end(), p.page) == pages_.end())
            pages_.push_back(p.page);

    size_t paged = 0;
    for (const std::string& page : pages_) paged = std::max(paged, rowsOnPage(page));
    const auto columns = static_cast<size_t>(std::max(1, info_.columns));
    const auto lines = [columns](size_t rows) { return static_cast<float>((rows + columns - 1) / columns); };
    width_ = columns > 1 ? 640 : 380;
    height_ = static_cast<int>(rowsTop() + (lines(paged) + lines(rowsOnPage(""))) * kRow + kMargin +
                               (hasDivider() ? kDivider : 0.0f));
}

size_t Editor::rowsOnPage(const std::string& page) const {
    return static_cast<size_t>(std::count_if(params_.infos().begin(), params_.infos().end(),
                                             [&page](const ParamInfo& p) { return p.page == page; }));
}

Rect Editor::graphRect() const {
    return {kMargin, kHeader, static_cast<float>(width_) - 2 * kMargin, graph_ ? graph_->height() : 0.0f};
}

Rect Editor::fileRect() const {
    const Rect graph = graphRect();
    return {kMargin, graph.bottom() + (graph_ ? 8.0f : 0.0f), graph.w, info_.fileKey.empty() ? 0.0f : kFile - 8.0f};
}

Rect Editor::tabRect(size_t index) const {
    const float top = fileRect().bottom() + 8.0f;
    const float w = (static_cast<float>(width_) - 2 * kMargin) / static_cast<float>(std::max<size_t>(1, pages_.size()));
    return {kMargin + static_cast<float>(index) * w, top, w, kTabs - 6.0f};
}

float Editor::rowsTop() const { return fileRect().bottom() + 8.0f + (pages_.empty() ? 0.0f : kTabs); }

std::vector<Editor::Row> Editor::visibleRows() const {
    std::vector<Row> rows;
    const auto columns = static_cast<size_t>(std::max(1, info_.columns));
    const float columnWidth =
        (static_cast<float>(width_) - 2 * kMargin - kColumnGap * static_cast<float>(columns - 1)) /
        static_cast<float>(columns);
    float top = rowsTop();
    const auto place = [&](const std::string& page, size_t reserved) {
        const size_t lines = (std::max(reserved, rowsOnPage(page)) + columns - 1) / columns;
        size_t n = 0;
        for (size_t i = 0; i < params_.size(); ++i) {
            if (params_.info(i).page != page) continue;
            const float x = kMargin + static_cast<float>(n / std::max<size_t>(1, lines)) * (columnWidth + kColumnGap);
            const float y = top + static_cast<float>(n % std::max<size_t>(1, lines)) * kRow;
            rows.push_back({i, {x, y, columnWidth, kRow}});
            ++n;
        }
        top += static_cast<float>(lines) * kRow;
    };
    if (!pages_.empty()) {
        size_t reserved = 0;
        for (const std::string& page : pages_) reserved = std::max(reserved, rowsOnPage(page));
        place(pages_[static_cast<size_t>(std::clamp(page_, 0, static_cast<int>(pages_.size()) - 1))], reserved);
    }
    if (hasDivider()) top += kDivider;
    place("", 0);
    return rows;
}

const Editor::Row* Editor::rowAt(const std::vector<Row>& rows, Point point) const {
    for (const Row& row : rows)
        if (row.rect.contains(point)) return &row;
    return nullptr;
}

Rect Editor::controlRect(const Row& row) const {
    const ParamInfo& p = params_.info(row.param);
    const bool wide = !p.choices.empty();
    return {row.rect.x + kLabel, row.rect.y + 3.0f, row.rect.w - kLabel - (wide ? 0.0f : kValue), row.rect.h - 6.0f};
}

Rect Editor::saveRect() const { return {static_cast<float>(width_) - kMargin - kSave, 5.0f, kSave, kHeader - 10.0f}; }

Rect Editor::presetRect() const {
    const float w = info_.columns > 1 ? 250.0f : 178.0f;
    return {saveRect().x - 6.0f - w, 5.0f, w, kHeader - 10.0f};
}

void Editor::paintHeader(Canvas& canvas) {
    const float middle = kHeader * 0.5f;
    canvas.text(kMargin, middle, info_.name, 12.5f, theme::text, Align::Left, true);

    const Rect box = presetRect(), save = saveRect();
    for (const Rect& r : {box, save}) {
        canvas.fillRect(r, theme::panel);
        canvas.strokeRect(r, theme::track, 1.0f);
    }
    canvas.text(box.x + 8, middle, kPrevious, 13.0f, theme::muted);
    canvas.text(box.right() - 8, middle, kNext, 13.0f, theme::muted, Align::Right);
    const std::string name = problem_.empty() ? presets_.currentName() + (presets_.isModified() ? " *" : "") : problem_;
    canvas.text(box.centerX(), middle, canvas.fitted(name, 11.0f, box.w - 2 * kArrow), 11.0f,
                problem_.empty() ? theme::text : theme::warning, Align::Center);
    canvas.text(save.centerX(), middle, "Save", 11.0f, theme::accent, Align::Center);
}

void Editor::presetResult(bool worked, const char* problem) {
    problem_ = worked ? "" : problem;
    if (worked) edits_.presetChanged();
}

void Editor::savePreset() {
    if (window_ == nullptr) return;
    const FileDialog dialog = {"Save preset",
                               "Beleth presets",
                               {kPresetExtension},
                               true,
                               presets_.prepareFolder() ? presets_.folder() : std::string(),
                               presets_.currentName()};
    window_->chooseFile(dialog, [this](const std::string& path) { presetResult(presets_.save(path), "Not saved"); });
}

float Editor::MenuItem::height() const { return note.empty() ? 21.0f : 34.0f; }

float Editor::menuHeight() const {
    float height = 4.0f;
    for (const MenuItem& item : menu_) height += item.height();
    return height;
}

// Opens below the anchor when there is room, and never leaves the window.
void Editor::openMenu(std::vector<MenuItem> items, Rect anchor, float width) {
    menu_ = std::move(items);
    const float bottom = static_cast<float>(height_) - 5.0f;
    const float height = std::min(menuHeight(), bottom - (kHeader - 3.0f));
    menuRect_ = {std::max(kMargin, anchor.right() - width), std::min(anchor.bottom(), bottom - height), width, height};
    menuScroll_ = 0.0f;
    float top = 0.0f;
    for (const MenuItem& item : menu_) {
        if (item.selected) scrollMenu(top - 0.5f * (height - item.height()));
        top += item.height();
    }
}

void Editor::scrollMenu(float distance) {
    menuScroll_ = std::clamp(menuScroll_ + distance, 0.0f, std::max(0.0f, menuHeight() - menuRect_.h));
}

void Editor::openChoiceMenu(const ParamInfo& p, Rect control) {
    std::vector<MenuItem> items;
    const double value = params_.get(p.id);
    for (size_t i = 0; i < p.choices.size(); ++i) {
        const double choice = p.min + static_cast<double>(i);
        items.push_back({p.choices[i], "", choice == value, false, [this, &p, choice] { editOnce(p, choice); }});
    }
    openMenu(std::move(items), control, control.w);
}

void Editor::openPresetMenu() {
    presets_.refresh();
    std::vector<MenuItem> items;
    const int current = presets_.current();
    bool hadUser = false;
    for (size_t i = 0; i < presets_.entries().size(); ++i) {
        const PresetBank::Entry& entry = presets_.entries()[i];
        const bool firstUser = entry.isUser() && !hadUser;
        hadUser = entry.isUser();
        items.push_back({entry.name, entry.note, static_cast<int>(i) == current, firstUser,
                         [this, i] { presetResult(presets_.load(i), "Not a preset for this plugin"); }});
    }
    if (window_ != nullptr && !presets_.folder().empty())
        items.push_back({"Open your preset folder", "", false, true, [this] {
                             if (presets_.prepareFolder()) window_->showFolder(presets_.folder());
                         }});
    openMenu(std::move(items), {saveRect().x, presetRect().y, saveRect().w, presetRect().h},
             std::min(static_cast<float>(width_) - 2 * kMargin, 400.0f));
}

void Editor::paintMenu(Canvas& canvas) {
    const Rect r = menuRect_;
    canvas.fillRect({r.x + 2, r.y + 2, r.w, r.h}, theme::text.withAlpha(0.10f));
    canvas.fillRect(r, theme::panel);
    canvas.pushClip(r);
    float top = r.y + 2.0f - menuScroll_;
    for (const MenuItem& item : menu_) {
        const Rect line = {r.x, top, r.w, item.height()};
        top += line.h;
        if (line.bottom() < r.y || line.y > r.bottom()) continue;
        if (item.newSection) canvas.fillRect({r.x, line.y, r.w, 1.0f}, theme::track);
        if (item.selected) canvas.fillRect({r.x, line.y, 3.0f, line.h}, theme::accent);
        const float first = item.note.empty() ? line.centerY() : line.y + 11.0f;
        canvas.text(r.x + 11, first, canvas.fitted(item.title, 11.5f, r.w - 22), 11.5f, theme::text, Align::Left,
                    item.selected);
        if (!item.note.empty())
            canvas.text(r.x + 11, line.y + 24.5f, canvas.fitted(item.note, 10.0f, r.w - 22), 10.0f, theme::muted);
    }
    canvas.popClip();
    const float all = menuHeight();
    if (all > r.h + 0.5f)
        canvas.fillRect({r.right() - 5, r.y + r.h * menuScroll_ / all + 1, 3, r.h * r.h / all - 2}, theme::track);
    canvas.strokeRect(r, theme::level, 1.0f);
}

void Editor::paintRow(Canvas& canvas, const Row& row) {
    const ParamInfo& p = params_.info(row.param);
    const double value = params_.get(p.id);
    const Rect c = controlRect(row);
    const float middle = row.rect.centerY();
    canvas.text(row.rect.x, middle, p.name, 11.5f, theme::text);

    if (usesSegments(p)) {
        const float w = c.w / static_cast<float>(p.choices.size());
        canvas.fillRect(c, theme::panel);
        for (size_t i = 0; i < p.choices.size(); ++i) {
            const Rect segment = {c.x + w * static_cast<float>(i), c.y, w, c.h};
            const bool selected = static_cast<size_t>(value) == i;
            if (selected) canvas.fillRect(segment, theme::accent);
            canvas.text(segment.centerX(), middle, p.choices[i], 11.0f, selected ? theme::panel : theme::muted,
                        Align::Center);
        }
        canvas.strokeRect(c, theme::track, 1.0f);
        return;
    }
    if (!p.choices.empty()) {
        canvas.fillRect(c, theme::panel);
        canvas.strokeRect(c, theme::track, 1.0f);
        canvas.text(c.x + 8, middle, kPrevious, 13.0f, theme::muted);
        canvas.text(c.right() - 8, middle, kNext, 13.0f, theme::muted, Align::Right);
        canvas.text(c.centerX(), middle, p.format(value), 11.0f, theme::text, Align::Center);
        return;
    }
    if (p.isToggle()) {
        const Rect box = {c.x, middle - 6.0f, 12.0f, 12.0f};
        canvas.fillRect(box, theme::panel);
        canvas.strokeRect(box, theme::level, 1.0f);
        if (value >= 0.5) canvas.fillRect(box.inset(3.0f, 3.0f), theme::accent);
        return;
    }

    const auto position = static_cast<float>(p.toNormalized(value));
    // Parameters around zero fill from their centre, so "nothing happens" looks empty.
    const bool bipolar = p.min < 0.0 && p.max > 0.0 && !p.minIsSilence && std::fabs(p.def) < 1e-9;
    const auto origin = bipolar ? static_cast<float>(p.toNormalized(0.0)) : 0.0f;
    const Rect bar = {c.x, middle - 2.0f, c.w, 4.0f};
    canvas.fillRect(bar, theme::track);
    const float from = std::min(origin, position), to = std::max(origin, position);
    canvas.fillRect({bar.x + from * bar.w, bar.y, (to - from) * bar.w, bar.h}, theme::accent);
    canvas.fillRect({bar.x + position * (bar.w - 3.0f), middle - 6.0f, 3.0f, 12.0f}, theme::text);
    canvas.text(row.rect.right(), middle, p.format(value), 11.0f, theme::text, Align::Right);
}

void Editor::paint(Canvas& canvas) {
    canvas.clear(theme::background);
    paintHeader(canvas);
    if (graph_) {
        const Rect area = graphRect();
        GraphContext graphContext = context();
        canvas.fillRect(area, theme::panel);
        graph_->paint(canvas, area, graphContext);
        canvas.strokeRect(area, theme::track, 1.0f);
    }
    if (!info_.fileKey.empty()) {
        const Rect file = fileRect();
        canvas.fillRect(file, theme::panel);
        canvas.strokeRect(file, theme::track, 1.0f);
        std::string path = params_.text(info_.fileKey);
        path = path.empty() ? info_.fileLabel : path.substr(path.find_last_of("/\\") + 1);
        canvas.text(file.x + 8, file.centerY(), canvas.fitted(std::move(path), 11.0f, file.w - 90), 11.0f, theme::text);
        canvas.text(file.right() - 8, file.centerY(), "Open file\xE2\x80\xA6", 11.0f, theme::accent, Align::Right);
    }
    for (size_t i = 0; i < pages_.size(); ++i) {
        const Rect tab = tabRect(i);
        const bool selected = static_cast<int>(i) == page_;
        canvas.text(tab.centerX(), tab.centerY(), pages_[i], 11.0f, selected ? theme::text : theme::muted,
                    Align::Center, selected);
        canvas.fillRect({tab.x, tab.bottom() - 2, tab.w, 2}, selected ? theme::accent : theme::track);
    }
    const std::vector<Row> rows = visibleRows();
    for (const Row& row : rows) paintRow(canvas, row);
    if (hasDivider()) {
        const auto shared =
            std::find_if(rows.begin(), rows.end(), [this](const Row& r) { return params_.info(r.param).page.empty(); });
        canvas.fillRect(
            {kMargin, shared->rect.y - kDivider * 0.5f - 0.5f, static_cast<float>(width_) - 2 * kMargin, 1.0f},
            theme::track);
    }
    if (!menu_.empty()) paintMenu(canvas);
}

void Editor::editOnce(const ParamInfo& p, double value) {
    edits_.beginEdit(p.id);
    edits_.changeParam(p.id, value);
    edits_.endEdit(p.id);
}

void Editor::pointerDown(const Pointer& pointer) {
    pointerUp();
    problem_.clear();
    if (!menu_.empty()) {
        // The action may open another menu, so the old one goes first.
        const std::vector<MenuItem> items = std::exchange(menu_, {});
        float top = menuRect_.y + 2.0f - menuScroll_;
        for (const MenuItem& item : items) {
            const Rect line = {menuRect_.x, top, menuRect_.w, item.height()};
            top += line.h;
            if (menuRect_.contains(pointer.position) && line.contains(pointer.position)) {
                item.action();
                break;
            }
        }
        return;
    }
    if (saveRect().contains(pointer.position)) {
        savePreset();
        return;
    }
    if (presetRect().contains(pointer.position)) {
        const int direction = arrowAt(presetRect(), pointer.position.x);
        if (direction == 0)
            openPresetMenu();
        else
            presetResult(presets_.step(direction), "Not a preset for this plugin");
        return;
    }
    if (graph_ && graphRect().contains(pointer.position)) {
        GraphContext graphContext = context();
        drag_ = Drag::Graph;
        graph_->pointerDown(pointer, graphRect(), graphContext);
        return;
    }
    if (!info_.fileKey.empty() && fileRect().contains(pointer.position)) {
        if (window_ != nullptr)
            window_->chooseFile({info_.fileLabel, "Audio files", {"wav", "flac", "aif", "aiff"}, false, "", ""},
                                [this](const std::string& path) { openFile(path); });
        return;
    }
    for (size_t i = 0; i < pages_.size(); ++i)
        if (tabRect(i).contains(pointer.position)) page_ = static_cast<int>(i);

    const std::vector<Row> rows = visibleRows();
    const Row* row = rowAt(rows, pointer.position);
    if (row == nullptr) return;
    const ParamInfo& p = params_.info(row->param);
    const double value = params_.get(p.id);
    if (pointer.reset) {
        editOnce(p, p.def);
        return;
    }
    const Rect c = controlRect(*row);
    if (usesSegments(p)) {
        if (c.contains(pointer.position))
            editOnce(p, std::floor((pointer.position.x - c.x) / c.w * static_cast<float>(p.choices.size())));
    } else if (!p.choices.empty()) {
        if (!c.contains(pointer.position)) return;
        const double count = p.max - p.min + 1.0;
        const int direction = arrowAt(c, pointer.position.x);
        if (direction == 0)
            openChoiceMenu(p, c);
        else
            editOnce(p, std::fmod(value + direction - p.min + count, count) + p.min);
    } else if (p.isToggle()) {
        editOnce(p, value >= 0.5 ? 0.0 : 1.0);
    } else {
        // Dragging is relative, so touching a control never makes the sound jump.
        drag_ = Drag::Param;
        dragParam_ = row->param;
        dragLastX_ = pointer.position.x;
        dragNormalized_ = p.toNormalized(value);
        edits_.beginEdit(p.id);
    }
}

void Editor::openFile(const std::string& path) {
    edits_.fileChosen(path);
    const int index = params_.indexOf(info_.fileParam);
    if (index >= 0) editOnce(params_.info(static_cast<size_t>(index)), 0.0);
}

void Editor::pointerDrag(const Pointer& pointer) {
    if (drag_ == Drag::Graph) {
        GraphContext graphContext = context();
        graph_->pointerDrag(pointer, graphRect(), graphContext);
    } else if (drag_ == Drag::Param) {
        const ParamInfo& p = params_.info(dragParam_);
        const float trackWidth = controlRect({dragParam_, {0, 0, visibleRows().front().rect.w, kRow}}).w;
        const float speed = pointer.fine ? 0.1f : 1.0f;
        dragNormalized_ += static_cast<double>((pointer.position.x - dragLastX_) / trackWidth * speed);
        dragLastX_ = pointer.position.x;
        edits_.changeParam(p.id, p.fromNormalized(dragNormalized_));
    }
}

void Editor::pointerUp() {
    if (drag_ == Drag::Graph) {
        GraphContext graphContext = context();
        graph_->pointerUp(graphContext);
    } else if (drag_ == Drag::Param) {
        edits_.endEdit(params_.info(dragParam_).id);
    }
    drag_ = Drag::None;
}

void Editor::wheel(const Pointer& pointer, float steps) {
    if (drag_ != Drag::None || steps == 0.0f) return;
    if (!menu_.empty()) {
        scrollMenu(-steps * 24.0f);
        return;
    }
    if (graph_ && graphRect().contains(pointer.position)) {
        GraphContext graphContext = context();
        graph_->wheel(pointer, steps, graphRect(), graphContext);
        return;
    }
    const std::vector<Row> rows = visibleRows();
    const Row* row = rowAt(rows, pointer.position);
    if (row == nullptr) return;
    const ParamInfo& p = params_.info(row->param);
    const double value = params_.get(p.id);
    if (p.isStepped())
        editOnce(p, p.clamp(value + (steps > 0.0f ? 1.0 : -1.0)));
    else
        editOnce(p,
                 p.fromNormalized(p.toNormalized(value) + static_cast<double>(steps) * (pointer.fine ? 0.002 : 0.02)));
}

bool Editor::tick() {
    std::vector<double> values(params_.size());
    for (size_t i = 0; i < values.size(); ++i) values[i] = params_.get(params_.info(i).id);
    bool changed = values != lastValues_ || page_ != lastPage_ || params_.textRevision() != lastText_;
    lastValues_ = std::move(values);
    lastPage_ = page_;
    lastText_ = params_.textRevision();
    if (graph_) {
        GraphContext graphContext = context();
        changed = graph_->tick(graphContext) || changed;
    }
    return changed;
}

}  // namespace bsp
