// SPDX-License-Identifier: MIT
// Base of the MIDI effects. Audio passes through untouched, so they can sit anywhere in a chain.
#pragma once

#include "bsp/core/plugin.hpp"
#include "bsp/core/tempo.hpp"

namespace bsp {

class NoteEffect : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override { sampleRate_ = sampleRate; }

    void reset() override {
        queue_.clear();
        sounding_.clear();
        telemetry_.clearKeys();
        now_ = 0;
        wasPlaying_ = false;
        forget();
    }

    void midi(const MidiMessage& m) final {
        if (m.isNoteOn()) {
            telemetry_.setKey(Telemetry::Input, m.data1, true);
            keyDown(m.channel(), m.data1, m.data2);
        } else if (m.isNoteOff()) {
            telemetry_.setKey(Telemetry::Input, m.data1, false);
            keyUp(m.channel(), m.data1);
        } else {
            if (m.isAllNotesOff()) {
                endNotes();
                forget();
                telemetry_.clearKeys();
            }
            other(m);
        }
    }

    void process(const AudioBlock& block) final {
        for (int c = 0; c < 2; ++c)
            if (block.out[c] != block.in[c]) std::copy_n(block.in[c], block.frames, block.out[c]);
        if (wasPlaying_ && !block.playing) stopped();
        wasPlaying_ = block.playing;
        run(block);
        queue_.takeUntil(now_ + block.frames, [this](const NoteQueue::Note& n) {
            const auto frame = static_cast<uint32_t>(std::max<int64_t>(0, n.time - now_));
            if (n.velocity > 0)
                pressNow(n.channel, n.key, n.velocity, frame);
            else
                releaseNow(n.channel, n.key, frame);
        });
        now_ += block.frames;
    }

protected:
    virtual void keyDown(int channel, int key, int velocity) = 0;
    virtual void keyUp(int channel, int key) = 0;
    // Controllers, pitch bend and the rest. Passed on unless a plugin has other plans.
    virtual void other(const MidiMessage& m) { send(m); }
    // Plans the notes that begin inside this block.
    virtual void run(const AudioBlock&) {}
    // The song has stopped. Notes that a sequence keeps repeating have to end here.
    virtual void stopped() {}
    // Every key counts as released from here on.
    virtual void forget() = 0;

    void send(const MidiMessage& m, uint32_t frame = 0) {
        if (midiOut_ != nullptr) midiOut_->send(m, frame);
    }

    // One note that was started or planned, kept until it is released. Its key may differ from the one that was played.
    struct Pressed {
        bool active = false;
        uint8_t channel = 0, key = 0;
        int64_t time = 0;
    };

    // Delays are in samples from the start of the block.
    Pressed press(int channel, int key, int velocity, int64_t delay = 0) {
        if (key < 0 || key > 127) return {};
        velocity = std::clamp(velocity, 1, 127);
        const auto c = static_cast<uint8_t>(channel), k = static_cast<uint8_t>(key);
        if (delay <= 0) {
            pressNow(channel, key, velocity, 0);
            return {true, c, k, now_ - 1};
        }
        return {queue_.add({now_ + delay, c, k, static_cast<uint8_t>(velocity)}), c, k, now_ + delay};
    }
    // Always ends the note, and never before it has begun.
    void release(Pressed& note, int64_t delay = 0) {
        if (!note.active) return;
        note.active = false;
        const int64_t time = std::max(now_ + delay, note.time + 1);
        if (time <= now_)
            releaseNow(note.channel, note.key, 0);
        else
            queue_.add({time, note.channel, note.key, 0});
    }
    void play(int channel, int key, int velocity, int64_t delay, int64_t length) {
        Pressed note = press(channel, key, velocity, std::max<int64_t>(0, delay));
        release(note, delay + std::max<int64_t>(1, length));
    }

    int64_t now() const { return now_; }

    // Ends everything that sounds and drops what was planned.
    void endNotes() {
        queue_.clear();
        sounding_.releaseAll([this](int channel, int key) {
            send(MidiMessage::noteOff(channel, key));
            telemetry_.setKey(Telemetry::Output, key, false);
        });
    }

    // 0 to 1, from a small generator that needs no memory and no system call.
    double random() {
        seed_ = seed_ * 1664525u + 1013904223u;
        return static_cast<double>(seed_ >> 8) / 16777216.0;
    }

    double sampleRate_ = 48000.0;

private:
    void pressNow(int channel, int key, int velocity, uint32_t frame) {
        if (!sounding_.press(channel, key)) send(MidiMessage::noteOff(channel, key), frame);
        send(MidiMessage::noteOn(channel, key, velocity), frame);
        telemetry_.setKey(Telemetry::Output, key, true);
    }
    void releaseNow(int channel, int key, uint32_t frame) {
        if (!sounding_.release(channel, key)) return;
        send(MidiMessage::noteOff(channel, key), frame);
        telemetry_.setKey(Telemetry::Output, key, false);
    }

    NoteQueue queue_;
    SoundingNotes sounding_;
    int64_t now_ = 0;
    bool wasPlaying_ = false;
    uint32_t seed_ = 12345;
};

// What a MIDI effect remembers about each key that is down.
template <typename T>
class PerKey {
public:
    T& at(int channel, int key) { return slots_[static_cast<size_t>((channel & 15) * 128 + (key & 127))]; }
    void clear() { slots_.fill(T{}); }

private:
    std::array<T, 16 * 128> slots_{};
};

}  // namespace bsp
