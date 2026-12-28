// SPDX-License-Identifier: MIT
// Passes things that are slow to build from the main thread to the audio thread, and the old ones back, because the
// audio thread must never allocate or free memory.
#pragma once

#include <atomic>
#include <memory>

namespace bsp {

template <typename T>
class Handover {
public:
    Handover() = default;
    ~Handover() {
        delete incoming_.load();
        delete retired_.load();
    }
    Handover(const Handover&) = delete;
    Handover& operator=(const Handover&) = delete;

    // Main thread. Replaces an offer that was not taken yet.
    void offer(std::unique_ptr<T> next) { delete incoming_.exchange(next.release(), std::memory_order_acq_rel); }
    void collect() { delete retired_.exchange(nullptr, std::memory_order_acq_rel); }
    bool canCollect() const { return retired_.load(std::memory_order_relaxed) != nullptr; }
    // While audio is stopped: puts the offer in place directly.
    void settle() {
        if (T* ready = incoming_.exchange(nullptr, std::memory_order_acq_rel)) current_.reset(ready);
        previous_.reset();
    }

    // Audio thread. Takes a new one, unless the last change is still going on. The old one stays until retire().
    bool take() {
        if (previous_ != nullptr || incoming_.load(std::memory_order_acquire) == nullptr) return false;
        previous_ = std::move(current_);
        current_.reset(incoming_.exchange(nullptr, std::memory_order_acq_rel));
        return true;
    }
    T* current() const { return current_.get(); }
    T* previous() const { return previous_.get(); }
    void retire() {
        if (previous_ != nullptr && retired_.load(std::memory_order_acquire) == nullptr)
            retired_.store(previous_.release(), std::memory_order_release);
    }

private:
    std::atomic<T*> incoming_{nullptr}, retired_{nullptr};
    std::unique_ptr<T> current_, previous_;
};

}  // namespace bsp
