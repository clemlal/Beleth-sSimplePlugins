// SPDX-License-Identifier: MIT
// MIDI messages, and the pieces every MIDI effect needs so that no note is ever left hanging.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace bsp {

struct MidiMessage {
    uint8_t status = 0, data1 = 0, data2 = 0;

    static MidiMessage noteOn(int channel, int key, int velocity) { return make(0x90, channel, key, velocity); }
    static MidiMessage noteOff(int channel, int key) { return make(0x80, channel, key, 64); }
    static MidiMessage controller(int channel, int number, int value) { return make(0xB0, channel, number, value); }
    static MidiMessage make(int kind, int channel, int data1, int data2) {
        return {static_cast<uint8_t>((kind & 0xF0) | (channel & 0x0F)), static_cast<uint8_t>(data1 & 0x7F),
                static_cast<uint8_t>(data2 & 0x7F)};
    }

    int kind() const { return status & 0xF0; }
    int channel() const { return status & 0x0F; }
    bool isNoteOn() const { return kind() == 0x90 && data2 > 0; }
    bool isNoteOff() const { return kind() == 0x80 || (kind() == 0x90 && data2 == 0); }
    bool isNote() const { return kind() == 0x80 || kind() == 0x90; }
    // "All sound off" and "all notes off", which hosts send when playback stops.
    bool isAllNotesOff() const { return kind() == 0xB0 && data1 >= 120; }
};

// What a processor sends during one block, always in order of time. Never allocates.
class MidiOut {
public:
    struct Event {
        uint32_t frame;
        MidiMessage message;
    };

    void clear() { count_ = 0; }
    // Frames given to send() count from here. The host layer moves it when it splits a block.
    void setOrigin(uint32_t frame) { origin_ = frame; }
    void send(const MidiMessage& message, uint32_t frame = 0) {
        // The last quarter is reserved for everything but new notes: a lost note is better than a stuck one.
        if (count_ >= (message.isNoteOn() ? kCapacity / 4 * 3 : kCapacity)) return;
        frame += origin_;
        size_t at = count_++;
        for (; at > 0 && events_[at - 1].frame > frame; --at) events_[at] = events_[at - 1];
        events_[at] = {frame, message};
    }
    const Event* begin() const { return events_.data(); }
    const Event* end() const { return events_.data() + count_; }

private:
    static constexpr size_t kCapacity = 4096;
    std::array<Event, kCapacity> events_{};
    size_t count_ = 0;
    uint32_t origin_ = 0;
};

// Knows which notes sound. Two sources may ask for the same key: it is released when the last one lets go.
class SoundingNotes {
public:
    // Returns false when the key was already down, in which case the receiver needs a release first.
    bool press(int channel, int key) { return count(channel, key)++ == 0; }
    // Returns true when the key has to be released now.
    bool release(int channel, int key) {
        uint8_t& c = count(channel, key);
        return c > 0 && --c == 0;
    }
    template <typename Function>
    void releaseAll(Function release) {
        for (int channel = 0; channel < 16; ++channel)
            for (int key = 0; key < 128; ++key)
                if (count(channel, key) > 0) {
                    count(channel, key) = 0;
                    release(channel, key);
                }
    }
    void clear() { counts_.fill(0); }

private:
    uint8_t& count(int channel, int key) { return counts_[static_cast<size_t>((channel & 15) * 128 + (key & 127))]; }
    std::array<uint8_t, 16 * 128> counts_{};
};

// Notes planned for later, sorted by time. At the same moment, releases come before new notes.
class NoteQueue {
public:
    struct Note {
        int64_t time;
        uint8_t channel, key, velocity;  // Velocity 0 is a release.
    };

    bool add(const Note& note) {
        if (count_ >= (note.velocity > 0 ? kCapacity / 2 : kCapacity)) return false;
        size_t at = count_++;
        for (; at > 0 && later(notes_[at - 1], note); --at) notes_[at] = notes_[at - 1];
        notes_[at] = note;
        return true;
    }
    // Hands out everything before the given time, oldest first.
    template <typename Function>
    void takeUntil(int64_t end, Function use) {
        size_t taken = 0;
        while (taken < count_ && notes_[taken].time < end) use(notes_[taken++]);
        std::copy(notes_.begin() + static_cast<std::ptrdiff_t>(taken),
                  notes_.begin() + static_cast<std::ptrdiff_t>(count_), notes_.begin());
        count_ -= taken;
    }
    void clear() { count_ = 0; }

private:
    static bool later(const Note& a, const Note& b) {
        return a.time != b.time ? a.time > b.time : a.velocity > 0 && b.velocity == 0;
    }
    static constexpr size_t kCapacity = 4096;
    std::array<Note, kCapacity> notes_{};
    size_t count_ = 0;
};

}  // namespace bsp
