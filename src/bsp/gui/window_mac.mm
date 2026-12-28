// SPDX-License-Identifier: MIT
// Built without ARC: the view class is registered at run time and owns nothing.
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

#include "bsp/gui/window.hpp"

namespace bsp {

namespace {

class MacWindow;

MacWindow* owner(id view) {
    void* pointer = nullptr;
    object_getInstanceVariable(view, "owner", &pointer);
    return static_cast<MacWindow*>(pointer);
}

Class viewClass();

class MacWindow final : public Window {
public:
    MacWindow(WindowClient& client, int logicalWidth, int logicalHeight)
        : client_(client), logicalWidth_(logicalWidth) {
        view_ = [[viewClass() alloc] initWithFrame:NSMakeRect(0, 0, logicalWidth, logicalHeight)];
        object_setInstanceVariable(view_, "owner", this);
    }

    ~MacWindow() override {
        stopTimer();
        object_setInstanceVariable(view_, "owner", nullptr);
        [view_ removeFromSuperview];
        [view_ release];
    }

    bool setParent(void* nativeHandle) override {
        auto* parent = static_cast<NSView*>(nativeHandle);
        if (parent == nil) return false;
        [parent addSubview:view_];
        startTimer();
        return true;
    }

    void setSize(int width, int height) override {
        [view_ setFrameSize:NSMakeSize(width, height)];
        repaint();
    }

    void setVisible(bool visible) override {
        [view_ setHidden:visible ? NO : YES];
        if (visible)
            startTimer();
        else
            stopTimer();
    }

    void repaint() override { [view_ setNeedsDisplay:YES]; }

    void chooseFile(const FileDialog& dialog, std::function<void(std::string)> done) override {
        NSSavePanel* panel = dialog.save ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
        panel.message = [NSString stringWithUTF8String:dialog.title.c_str()];
        if (!dialog.name.empty()) panel.nameFieldStringValue = [NSString stringWithUTF8String:dialog.name.c_str()];
        if (!dialog.folder.empty())
            panel.directoryURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:dialog.folder.c_str()]
                                            isDirectory:YES];
        NSMutableArray<NSString*>* types = [NSMutableArray array];
        for (const std::string& extension : dialog.extensions)
            [types addObject:[NSString stringWithUTF8String:extension.c_str()]];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        panel.allowedFileTypes = types;  // The replacement needs macOS 11.
#pragma clang diagnostic pop
        if ([panel runModal] == NSModalResponseOK && panel.URL != nil) done(panel.URL.fileSystemRepresentation);
    }

    void showFolder(const std::string& path) override {
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]
                                                          isDirectory:YES]];
    }

    void draw() {
        const NSRect bounds = [view_ bounds];
        const CGFloat backing = view_.window != nil ? view_.window.backingScaleFactor : 2.0;
        const int width = static_cast<int>(bounds.size.width * backing);
        const int height = static_cast<int>(bounds.size.height * backing);
        if (width <= 0 || height <= 0) return;
        canvas_.resize(width, height, static_cast<float>(width) / static_cast<float>(logicalWidth_));
        client_.paint(canvas_);

        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGDataProviderRef provider = CGDataProviderCreateWithData(
            nullptr, canvas_.pixels(), static_cast<size_t>(width) * static_cast<size_t>(height) * 4, nullptr);
        CGImageRef image = CGImageCreate(
            static_cast<size_t>(width), static_cast<size_t>(height), 8, 32, static_cast<size_t>(width) * 4, space,
            static_cast<CGBitmapInfo>(kCGImageAlphaNoneSkipFirst) | kCGBitmapByteOrder32Little, provider, nullptr,
            false, kCGRenderingIntentDefault);
        CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
        CGContextSaveGState(context);
        CGContextTranslateCTM(context, 0, bounds.size.height);
        CGContextScaleCTM(context, 1, -1);
        CGContextDrawImage(context, CGRectMake(0, 0, bounds.size.width, bounds.size.height), image);
        CGContextRestoreGState(context);
        CGImageRelease(image);
        CGDataProviderRelease(provider);
        CGColorSpaceRelease(space);
    }

    Pointer pointer(NSEvent* event) const {
        const NSPoint p = [view_ convertPoint:event.locationInWindow fromView:nil];
        const float toLogical = static_cast<float>(logicalWidth_ / std::max<CGFloat>(1.0, view_.bounds.size.width));
        Pointer result;
        result.position = {static_cast<float>(p.x) * toLogical, static_cast<float>(p.y) * toLogical};
        const NSEventModifierFlags flags = event.modifierFlags;
        result.fine = (flags & NSEventModifierFlagShift) != 0;
        result.reset = (flags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) != 0;
        return result;
    }

    WindowClient& client() { return client_; }

private:
    void startTimer() {
        if (timer_ != nullptr) return;
        CFRunLoopTimerContext context = {0, this, nullptr, nullptr, nullptr};
        timer_ = CFRunLoopTimerCreate(
            nullptr, CFAbsoluteTimeGetCurrent(), 1.0 / 30.0, 0, 0,
            [](CFRunLoopTimerRef, void* info) {
                auto* self = static_cast<MacWindow*>(info);
                if (self->client_.tick()) self->repaint();
            },
            &context);
        CFRunLoopAddTimer(CFRunLoopGetMain(), timer_, kCFRunLoopCommonModes);
    }

    void stopTimer() {
        if (timer_ == nullptr) return;
        CFRunLoopTimerInvalidate(timer_);
        CFRelease(timer_);
        timer_ = nullptr;
    }

    WindowClient& client_;
    int logicalWidth_;
    NSView* view_ = nil;
    CFRunLoopTimerRef timer_ = nullptr;
    Canvas canvas_;
};

void drawRect(id self, SEL, NSRect) {
    if (MacWindow* w = owner(self)) w->draw();
}
void mouseDown(id self, SEL, NSEvent* event) {
    if (MacWindow* w = owner(self)) {
        Pointer p = w->pointer(event);
        p.reset = p.reset || event.clickCount == 2;
        w->client().pointerDown(p);
        w->repaint();
    }
}
void rightMouseDown(id self, SEL, NSEvent* event) {
    if (MacWindow* w = owner(self)) {
        Pointer p = w->pointer(event);
        p.reset = true;
        w->client().pointerDown(p);
        w->client().pointerUp();
        w->repaint();
    }
}
void mouseDragged(id self, SEL, NSEvent* event) {
    if (MacWindow* w = owner(self)) {
        w->client().pointerDrag(w->pointer(event));
        w->repaint();
    }
}
void mouseUp(id self, SEL, NSEvent*) {
    if (MacWindow* w = owner(self)) {
        w->client().pointerUp();
        w->repaint();
    }
}
void scrollWheel(id self, SEL, NSEvent* event) {
    if (MacWindow* w = owner(self)) {
        // macOS turns Shift + wheel into horizontal scrolling.
        double delta = event.scrollingDeltaY != 0.0 ? event.scrollingDeltaY : event.scrollingDeltaX;
        if (event.hasPreciseScrollingDeltas) delta *= 0.1;
        w->client().wheel(w->pointer(event), static_cast<float>(delta));
        w->repaint();
    }
}
BOOL yes(id, SEL) { return YES; }
BOOL acceptsFirstMouse(id, SEL, NSEvent*) { return YES; }

// Objective-C class names are global to the process, and several of our plugins (or several formats of one) can be
// loaded together. A name derived from an address inside this binary is always unique.
Class viewClass() {
    static Class registered = [] {
        static char anchor;
        NSString* name = [NSString stringWithFormat:@"BelethPluginView_%p", static_cast<void*>(&anchor)];
        Class c = objc_allocateClassPair([NSView class], name.UTF8String, 0);
        class_addIvar(c, "owner", sizeof(void*), alignof(void*) == 8 ? 3 : 2, "^v");
        const auto method = [c](SEL selector, auto* function, const char* types) {
            class_addMethod(c, selector, reinterpret_cast<IMP>(function), types);
        };
        method(@selector(drawRect:), &drawRect, "v@:{CGRect={CGPoint=dd}{CGSize=dd}}");
        method(@selector(mouseDown:), &mouseDown, "v@:@");
        method(@selector(rightMouseDown:), &rightMouseDown, "v@:@");
        method(@selector(mouseDragged:), &mouseDragged, "v@:@");
        method(@selector(mouseUp:), &mouseUp, "v@:@");
        method(@selector(scrollWheel:), &scrollWheel, "v@:@");
        method(@selector(isFlipped), &yes, "c@:");
        method(@selector(isOpaque), &yes, "c@:");
        method(@selector(acceptsFirstMouse:), &acceptsFirstMouse, "c@:@");
        objc_registerClassPair(c);
        return c;
    }();
    return registered;
}

}  // namespace

std::unique_ptr<Window> Window::create(WindowClient& client, int logicalWidth, int logicalHeight) {
    return std::make_unique<MacWindow>(client, logicalWidth, logicalHeight);
}

}  // namespace bsp
