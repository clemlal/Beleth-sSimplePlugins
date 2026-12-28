// SPDX-License-Identifier: MIT
// The only part of the UI that knows about the operating system.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "bsp/gui/canvas.hpp"

namespace bsp {

struct Pointer {
    Point position;
    bool fine = false;   // Shift held: slow, precise movement.
    bool reset = false;  // Double click, right click, or Ctrl/Cmd click: back to default.
};

class WindowClient {
public:
    virtual ~WindowClient() = default;
    virtual void paint(Canvas& canvas) = 0;
    virtual void pointerDown(const Pointer& pointer) = 0;
    virtual void pointerDrag(const Pointer& pointer) = 0;
    virtual void pointerUp() = 0;
    virtual void wheel(const Pointer& pointer, float steps) = 0;
    // About 30 times per second while visible. Returns true when a repaint is needed.
    virtual bool tick() = 0;
};

struct FileDialog {
    std::string title;
    std::string kind;  // What the files are, for example "Audio files".
    std::vector<std::string> extensions;
    bool save = false;
    std::string folder;  // Where a save dialog starts.
    std::string name;    // Suggested file name, without its extension.
};

class Window {
public:
    // logicalWidth is the width the client draws at; the window scales it to its real size.
    static std::unique_ptr<Window> create(WindowClient& client, int logicalWidth, int logicalHeight);
    virtual ~Window() = default;

    virtual bool setParent(void* nativeHandle) = 0;
    virtual void setSize(int width, int height) = 0;  // Host units: points on macOS, pixels elsewhere.
    virtual void setVisible(bool visible) = 0;
    virtual void repaint() = 0;
    // Linux only: the host's timer drives the event loop.
    virtual void pump() {}
    // Calls back on the main thread, and only when a file was chosen.
    virtual void chooseFile(const FileDialog& dialog, std::function<void(std::string)> done) = 0;
    // Opens a folder in Finder, Explorer or the desktop's file manager.
    virtual void showFolder(const std::string& path) = 0;
};

}  // namespace bsp
