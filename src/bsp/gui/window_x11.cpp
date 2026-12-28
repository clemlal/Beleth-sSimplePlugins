// SPDX-License-Identifier: MIT
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "bsp/gui/window.hpp"

namespace bsp {

namespace {

// Folder and preset names come from the user, so everything that reaches the shell goes through here.
std::string quoted(const std::string& text) {
    std::string result = "'";
    for (const char c : text) result += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return result + "'";
}

// X11 has no file dialog of its own, so ask the desktop's helper program.
std::string runDialogHelper(const FileDialog& dialog) {
    std::string patterns, start = dialog.folder.empty() ? "." : dialog.folder;
    for (const std::string& extension : dialog.extensions) patterns += (patterns.empty() ? "*." : " *.") + extension;
    if (dialog.save) start += "/" + dialog.name + "." + dialog.extensions.front();
    const std::array<std::string, 2> commands = {
        "zenity --file-selection --title=" + quoted(dialog.title) +
            " --file-filter=" + quoted(dialog.kind + " | " + patterns) +
            (dialog.save ? " --save --confirm-overwrite --filename=" + quoted(start) : "") + " 2>/dev/null",
        "kdialog --title " + quoted(dialog.title) + (dialog.save ? " --getsavefilename " : " --getopenfilename ") +
            quoted(start) + " " + quoted(patterns) + " 2>/dev/null"};
    for (const std::string& command : commands) {
        FILE* pipe = popen(command.c_str(), "r");
        if (pipe == nullptr) continue;
        std::string output;
        char buffer[512];
        while (fgets(buffer, sizeof(buffer), pipe) != nullptr) output += buffer;
        const int status = pclose(pipe);
        while (!output.empty() && output.back() == '\n') output.pop_back();
        if (status == 0 && !output.empty()) return output;
        if (status != -1 && (status >> 8) == 1) return {};  // Cancelled: do not open the other helper.
    }
    return {};
}

struct DialogResult {
    std::mutex mutex;
    bool ready = false;
    std::string path;
};

class X11Window final : public Window {
public:
    X11Window(WindowClient& client, int logicalWidth, int logicalHeight)
        : client_(client), logicalWidth_(logicalWidth), width_(logicalWidth), height_(logicalHeight) {
        display_ = XOpenDisplay(nullptr);
    }

    ~X11Window() override {
        if (display_ == nullptr) return;
        if (context_ != nullptr) XFreeGC(display_, context_);
        if (window_ != 0) XDestroyWindow(display_, window_);
        XCloseDisplay(display_);
    }

    bool setParent(void* nativeHandle) override {
        if (display_ == nullptr) return false;
        const auto parent = static_cast<::Window>(reinterpret_cast<uintptr_t>(nativeHandle));
        if (window_ != 0) {
            XReparentWindow(display_, window_, parent, 0, 0);
            XFlush(display_);
            return true;
        }
        XSetWindowAttributes attributes = {};
        attributes.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask;
        window_ = XCreateWindow(display_, parent, 0, 0, static_cast<unsigned>(width_), static_cast<unsigned>(height_),
                                0, CopyFromParent, InputOutput, nullptr, CWEventMask, &attributes);
        // XEmbed hosts look for this property before they map the window.
        const Atom embedInfo = XInternAtom(display_, "_XEMBED_INFO", False);
        const long embedData[2] = {0, 1};
        XChangeProperty(display_, window_, embedInfo, embedInfo, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(embedData), 2);
        context_ = XCreateGC(display_, window_, 0, nullptr);
        XMapWindow(display_, window_);
        XFlush(display_);
        return true;
    }

    void setSize(int width, int height) override {
        width_ = std::max(1, width);
        height_ = std::max(1, height);
        if (window_ != 0)
            XResizeWindow(display_, window_, static_cast<unsigned>(width_), static_cast<unsigned>(height_));
        dirty_ = true;
    }

    void setVisible(bool visible) override {
        if (window_ == 0) return;
        if (visible)
            XMapWindow(display_, window_);
        else
            XUnmapWindow(display_, window_);
        XFlush(display_);
    }

    void repaint() override { dirty_ = true; }

    void pump() override {
        if (window_ == 0) return;
        while (XPending(display_) > 0) {
            XEvent event;
            XNextEvent(display_, &event);
            handle(event);
        }
        deliverChosenFile();
        if (client_.tick()) dirty_ = true;
        if (dirty_) draw();
    }

    void chooseFile(const FileDialog& dialog, std::function<void(std::string)> done) override {
        if (dialog_ != nullptr) return;
        dialog_ = std::make_shared<DialogResult>();
        dialogDone_ = std::move(done);
        // Detached, and sharing only the result, so closing the plugin window never waits for the dialog.
        std::thread([result = dialog_, dialog] {
            std::string path = runDialogHelper(dialog);
            const std::lock_guard<std::mutex> lock(result->mutex);
            result->path = std::move(path);
            result->ready = true;
        }).detach();
    }

    void showFolder(const std::string& path) override {
        // The trailing & gives control back at once.
        if (std::system(("xdg-open " + quoted(path) + " >/dev/null 2>&1 &").c_str()) != 0) return;
    }

private:
    void deliverChosenFile() {
        if (dialog_ == nullptr) return;
        std::string path;
        {
            const std::lock_guard<std::mutex> lock(dialog_->mutex);
            if (!dialog_->ready) return;
            path = dialog_->path;
        }
        dialog_.reset();
        if (!path.empty()) dialogDone_(path);
        dirty_ = true;
    }

    Pointer pointer(int x, int y, unsigned state) const {
        const float toLogical = static_cast<float>(logicalWidth_) / static_cast<float>(width_);
        Pointer result;
        result.position = {static_cast<float>(x) * toLogical, static_cast<float>(y) * toLogical};
        result.fine = (state & ShiftMask) != 0;
        result.reset = (state & ControlMask) != 0;
        return result;
    }

    void handle(const XEvent& event) {
        switch (event.type) {
            case Expose: dirty_ = true; break;
            case ButtonPress: {
                const XButtonEvent& button = event.xbutton;
                Pointer p = pointer(button.x, button.y, button.state);
                if (button.button == Button4 || button.button == Button5) {
                    client_.wheel(p, button.button == Button4 ? 1.0f : -1.0f);
                } else if (button.button == Button1 || button.button == Button3) {
                    const bool isDouble = button.button == Button1 && button.time - lastClick_ < 300;
                    lastClick_ = button.time;
                    p.reset = p.reset || isDouble || button.button == Button3;
                    client_.pointerDown(p);
                }
                dirty_ = true;
                break;
            }
            case MotionNotify:
                client_.pointerDrag(pointer(event.xmotion.x, event.xmotion.y, event.xmotion.state));
                dirty_ = true;
                break;
            case ButtonRelease:
                if (event.xbutton.button == Button1 || event.xbutton.button == Button3) client_.pointerUp();
                dirty_ = true;
                break;
            default: break;
        }
    }

    void draw() {
        dirty_ = false;
        canvas_.resize(width_, height_, static_cast<float>(width_) / static_cast<float>(logicalWidth_));
        client_.paint(canvas_);
        XWindowAttributes attributes;
        XGetWindowAttributes(display_, window_, &attributes);
        XImage* image = XCreateImage(display_, attributes.visual, static_cast<unsigned>(attributes.depth), ZPixmap, 0,
                                     reinterpret_cast<char*>(const_cast<uint32_t*>(canvas_.pixels())),
                                     static_cast<unsigned>(canvas_.width()), static_cast<unsigned>(canvas_.height()),
                                     32, canvas_.width() * 4);
        if (image == nullptr) return;
        XPutImage(display_, window_, context_, image, 0, 0, 0, 0, static_cast<unsigned>(canvas_.width()),
                  static_cast<unsigned>(canvas_.height()));
        image->data = nullptr;  // Owned by the canvas.
        XDestroyImage(image);
        XFlush(display_);
    }

    WindowClient& client_;
    int logicalWidth_;
    int width_, height_;
    Display* display_ = nullptr;
    ::Window window_ = 0;
    GC context_ = nullptr;
    Time lastClick_ = 0;
    bool dirty_ = true;
    Canvas canvas_;
    std::shared_ptr<DialogResult> dialog_;
    std::function<void(std::string)> dialogDone_;
};

}  // namespace

std::unique_ptr<Window> Window::create(WindowClient& client, int logicalWidth, int logicalHeight) {
    return std::make_unique<X11Window>(client, logicalWidth, logicalHeight);
}

}  // namespace bsp
