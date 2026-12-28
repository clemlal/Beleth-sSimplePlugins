// SPDX-License-Identifier: MIT
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// windows.h must come first.
#include <windows.h>

#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cwchar>

#include "bsp/gui/window.hpp"

namespace bsp {

namespace {

constexpr UINT_PTR kTimer = 1;

std::wstring widen(const std::string& utf8) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), result.data(), length);
    return result;
}

std::string narrow(const wchar_t* text) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(std::max(1, length)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
    result.pop_back();
    return result;
}

HINSTANCE thisModule() {
    static const char anchor = 0;
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&anchor), &module);
    return module;
}

class WinWindow final : public Window {
public:
    WinWindow(WindowClient& client, int logicalWidth, int logicalHeight)
        : client_(client), logicalWidth_(logicalWidth), width_(logicalWidth), height_(logicalHeight) {
        // Unique per loaded binary, because several of our plugins can share one host process.
        swprintf(className_, sizeof(className_) / sizeof(className_[0]), L"BelethPluginWindow_%p",
                 static_cast<void*>(this));
        WNDCLASSEXW windowClass = {};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.style = CS_DBLCLKS;
        windowClass.lpfnWndProc = &WinWindow::procedure;
        windowClass.hInstance = thisModule();
        windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
        windowClass.lpszClassName = className_;
        RegisterClassExW(&windowClass);
    }

    ~WinWindow() override {
        if (handle_ != nullptr) {
            KillTimer(handle_, kTimer);
            SetWindowLongPtrW(handle_, GWLP_USERDATA, 0);
            DestroyWindow(handle_);
        }
        UnregisterClassW(className_, thisModule());
    }

    bool setParent(void* nativeHandle) override {
        auto* parent = static_cast<HWND>(nativeHandle);
        if (handle_ != nullptr) return ::SetParent(handle_, parent) != nullptr;
        handle_ = CreateWindowExW(0, className_, L"", WS_CHILD | WS_VISIBLE, 0, 0, width_, height_, parent, nullptr,
                                  thisModule(), nullptr);
        if (handle_ == nullptr) return false;
        SetWindowLongPtrW(handle_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetTimer(handle_, kTimer, 33, nullptr);
        return true;
    }

    void setSize(int width, int height) override {
        width_ = width;
        height_ = height;
        if (handle_ != nullptr) SetWindowPos(handle_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER);
        repaint();
    }

    void setVisible(bool visible) override {
        if (handle_ != nullptr) ShowWindow(handle_, visible ? SW_SHOW : SW_HIDE);
    }

    void repaint() override {
        if (handle_ != nullptr) InvalidateRect(handle_, nullptr, FALSE);
    }

    void chooseFile(const FileDialog& request, std::function<void(std::string)> done) override {
        std::string patterns;
        for (const std::string& extension : request.extensions)
            patterns += (patterns.empty() ? "*." : ";*.") + extension;
        std::wstring filter = widen(request.kind);
        filter.push_back(L'\0');
        filter += widen(patterns);
        filter.push_back(L'\0');
        const std::wstring title = widen(request.title), folder = widen(request.folder);
        const std::wstring extension = widen(request.extensions.front());
        wchar_t path[4096] = L"";
        widen(request.name).copy(path, sizeof(path) / sizeof(path[0]) - 1);
        OPENFILENAMEW dialog = {};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = handle_;
        dialog.lpstrFilter = filter.c_str();
        dialog.lpstrFile = path;
        dialog.nMaxFile = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
        dialog.lpstrTitle = title.c_str();
        dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
        dialog.lpstrDefExt = extension.c_str();
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (request.save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        if (request.save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) done(narrow(path));
    }

    void showFolder(const std::string& path) override {
        ShellExecuteW(handle_, L"explore", widen(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

private:
    Pointer pointer(int x, int y) const {
        const float toLogical = static_cast<float>(logicalWidth_) / static_cast<float>(std::max(1, width_));
        Pointer result;
        result.position = {static_cast<float>(x) * toLogical, static_cast<float>(y) * toLogical};
        result.fine = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        result.reset = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        return result;
    }

    void paint() {
        PAINTSTRUCT paint;
        HDC context = BeginPaint(handle_, &paint);
        canvas_.resize(width_, height_, static_cast<float>(width_) / static_cast<float>(logicalWidth_));
        client_.paint(canvas_);
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = canvas_.width();
        info.bmiHeader.biHeight = -canvas_.height();  // Top to bottom.
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        SetDIBitsToDevice(context, 0, 0, static_cast<DWORD>(canvas_.width()), static_cast<DWORD>(canvas_.height()), 0,
                          0, 0, static_cast<UINT>(canvas_.height()), canvas_.pixels(), &info, DIB_RGB_COLORS);
        EndPaint(handle_, &paint);
    }

    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
            case WM_PAINT: paint(); return 0;
            case WM_ERASEBKGND: return 1;
            case WM_TIMER:
                if (client_.tick()) repaint();
                return 0;
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN: {
                Pointer p = pointer(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
                p.reset = p.reset || message != WM_LBUTTONDOWN;
                SetCapture(handle_);
                client_.pointerDown(p);
                repaint();
                return 0;
            }
            case WM_MOUSEMOVE:
                if (GetCapture() == handle_) {
                    client_.pointerDrag(pointer(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)));
                    repaint();
                }
                return 0;
            case WM_LBUTTONUP:
            case WM_RBUTTONUP: ReleaseCapture(); return 0;
            case WM_CAPTURECHANGED:
                client_.pointerUp();
                repaint();
                return 0;
            case WM_MOUSEWHEEL: {
                POINT position = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(handle_, &position);
                client_.wheel(pointer(position.x, position.y),
                              static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA));
                repaint();
                return 0;
            }
            default: return DefWindowProcW(handle_, message, wParam, lParam);
        }
    }

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        auto* self = reinterpret_cast<WinWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        return self != nullptr ? self->handle(message, wParam, lParam)
                               : DefWindowProcW(window, message, wParam, lParam);
    }

    WindowClient& client_;
    int logicalWidth_;
    int width_, height_;
    HWND handle_ = nullptr;
    wchar_t className_[64] = L"";
    Canvas canvas_;
};

}  // namespace

std::unique_ptr<Window> Window::create(WindowClient& client, int logicalWidth, int logicalHeight) {
    return std::make_unique<WinWindow>(client, logicalWidth, logicalHeight);
}

}  // namespace bsp
