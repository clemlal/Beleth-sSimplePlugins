// SPDX-License-Identifier: MIT
// Plays one recording across the keyboard. Comes with a few notes and opens your own.
// Loop crossfades keep an even level however alike the two parts are, after M. Fink, M. Holters and U. Zoelzer,
// "Signal-Matched Power-Complementary Cross-Fading and Dry-Wet Mixing", DAFx 2016.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/audio_file.hpp"
#include "bsp/dsp/envelope.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/pitch_detector.hpp"
#include "bsp/dsp/pitched_sample.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::sampler {

extern const BuiltInAudio kBuiltIn[];
extern const size_t kBuiltInCount;

namespace {

enum Id : uint32_t {
    kSound = 1,
    kRoot,
    kTranspose,
    kTune,
    kFollow,
    kWhole,
    kStart,
    kEnd,
    kLoop,
    kLoopStart,
    kLoopFade,
    kAttack,
    kDecay,
    kSustain,
    kRelease,
    kVelocity,
    kVoices,
    kLowKey,
    kHighKey,
    kPan,
    kVolume
};
constexpr const char* kFileKey = "sample_file";
constexpr double kMaxSeconds = 120.0;
constexpr int kMaxVoices = 32, kSlots = kMaxVoices + 16;
constexpr size_t kFirstPlayhead = 2, kPlayheads = 8;

// The key a recording sounds at, or -1 when it has no clear pitch, like a drum.
int findKey(const AudioData& audio) {
    if (audio.frames() == 0) return -1;
    PitchDetector detector;
    detector.prepare(audio.sampleRate, 27.0, 2500.0);
    constexpr int kLooks = 16;
    std::vector<double> notes;
    for (int look = 0; look < kLooks; ++look) {
        const size_t begin = audio.frames() * static_cast<size_t>(look) / kLooks;
        for (size_t i = 0; i < detector.window(); ++i) {
            float mix = 0.0f;
            if (begin + i < audio.frames())
                for (const std::vector<float>& channel : audio.channels) mix += channel[begin + i];
            detector.push(mix);
        }
        const PitchDetector::Result found = detector.detect();
        if (found.period > 0.0 && found.clarity > 0.9)
            notes.push_back(69.0 + 12.0 * std::log2(audio.sampleRate / found.period / 440.0));
    }
    if (notes.size() < kLooks / 4) return -1;
    std::nth_element(notes.begin(), notes.begin() + static_cast<std::ptrdiff_t>(notes.size() / 2), notes.end());
    return std::clamp(static_cast<int>(std::lround(notes[notes.size() / 2])), 0, 127);
}

struct Recording {
    AudioData audio;
    double key = -1.0;
};

Recording loadRecording(int choice, const std::string& file) {
    Recording r;
    r.audio = loadChosenAudio(kBuiltIn, kBuiltInCount, choice, file, kMaxSeconds);
    r.key = choice > 0 && static_cast<size_t>(choice) <= kBuiltInCount ? kBuiltIn[choice - 1].key : findKey(r.audio);
    return r;
}

double rootKey(const ParamStore& params, double foundKey) {
    const int chosen = params.geti(kRoot);
    return chosen >= 0 ? chosen : foundKey >= 0.0 ? foundKey : 60.0;
}

// Which part of the recording plays, in frames of the recording.
struct Region {
    double start = 0.0, end = 0.0, loopStart = 0.0, fade = 0.0;
    bool loop = false;
};

Region regionOf(const ParamStore& params, size_t frames, double sampleRate) {
    Region r;
    const auto length = static_cast<double>(frames);
    r.start = length * std::min(params.get(kStart), params.get(kEnd)) * 0.01;
    r.end = length * std::max(params.get(kStart), params.get(kEnd)) * 0.01;
    // The loop starts somewhere between the start and the end, and is at least 1 ms long.
    const double shortest = 0.001 * sampleRate;
    r.loop = params.on(kLoop) && r.end - r.start > 2.0 * shortest;
    r.loopStart = std::clamp(length * params.get(kLoopStart) * 0.01, r.start, std::max(r.start, r.end - shortest));
    r.fade = std::min({params.get(kLoopFade) * 0.001 * sampleRate, r.end - r.loopStart, r.loopStart});
    return r;
}

// Everything the audio thread needs. Never changes once it has been handed over.
struct Engine {
    std::shared_ptr<const PitchedSample> sound;
    Region region;
    float likeness = 0.0f;  // Of the two parts that the loop fades between: 0 for unrelated, 1 for the same.
};

// How alike two parts of a recording are, from -1 to 1.
double likeness(const AudioData& audio, size_t a, size_t b, size_t frames) {
    double both = 0.0, first = 1e-12, second = 1e-12;
    for (const std::vector<float>& channel : audio.channels)
        for (size_t i = 0; i < frames; ++i) {
            const auto x = static_cast<double>(channel[a + i]), y = static_cast<double>(channel[b + i]);
            both += x * y;
            first += x * x;
            second += y * y;
        }
    return both / std::sqrt(first * second);
}

// Moves the start of the loop by up to 12 ms to where the wave continues best, so that even short fades are smooth.
void alignLoop(const AudioData& audio, Region& region) {
    const auto frames = static_cast<std::ptrdiff_t>(audio.frames());
    const auto window = static_cast<std::ptrdiff_t>(0.02 * audio.sampleRate);
    const auto reach =
        static_cast<std::ptrdiff_t>(std::min(0.012 * audio.sampleRate, 0.25 * (region.end - region.loopStart)));
    const auto end = static_cast<std::ptrdiff_t>(region.end), start = static_cast<std::ptrdiff_t>(region.loopStart);
    region.end = static_cast<double>(end);
    region.loopStart = static_cast<double>(start);
    // Compares what comes just before both points: that is where the fade ends.
    if (end - window < 0 || end > frames) return;
    double best = -2.0;
    for (std::ptrdiff_t move = -reach; move <= reach; ++move) {
        const std::ptrdiff_t at = start + move - window;
        if (at < 0 || static_cast<double>(start + move) < region.start) continue;
        const double alike =
            likeness(audio, static_cast<size_t>(end - window), static_cast<size_t>(at), static_cast<size_t>(window));
        if (alike > best) {
            best = alike;
            region.loopStart = static_cast<double>(start + move);
        }
    }
    region.fade = std::floor(std::min(region.fade, region.loopStart));
}

struct Voice {
    const Engine* engine = nullptr;
    Envelope envelope;
    int key = -1;
    uint64_t age = 0;
    float gain = 0.0f;
    double position = 0.0;
    // After a jump, where the voice was before, fading out.
    double ghost = 0.0;
    float ghostGain = 0.0f;
};

class SamplerProcessor final : public Processor {
public:
    using Processor::Processor;

    ~SamplerProcessor() override {
        delete incoming_.load();
        delete retired_.load();
    }

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        ghostStep_ = static_cast<float>(1.0 / (0.005 * sampleRate));
        for (Smoothed* s : {&left_, &right_}) s->prepare(sampleRate);
        for (PeakMeter& m : meters_) m.prepare(sampleRate);
        // Audio is stopped, so the sound can be put in place directly.
        stop();
        rebuild();
        if (Engine* ready = incoming_.exchange(nullptr)) current_.reset(ready);
        previous_.reset();
        prepared_ = true;
    }

    void reset() override {
        stop();
        bend_ = 0.0f;
        updateLevels();
        left_.snap();
        right_.snap();
    }

    uint32_t tail() const override {
        // Two octaves down, a sound that plays to its end takes four times as long.
        const double whole = params_.on(kWhole) ? 4000.0 * seconds_.load(std::memory_order_relaxed) : 0.0;
        return msToSamples(std::max(whole, 2.0 * params_.get(kRelease)), sampleRate_);
    }

    bool wantsMainThread() const override {
        if (!prepared_) return false;
        if (retired_.load(std::memory_order_relaxed) != nullptr) return true;
        if (params_.textRevision() != builtRevision_.load(std::memory_order_relaxed)) return true;
        for (size_t i = 0; i < std::size(kShape); ++i)
            if (params_.get(kShape[i]) != built_[i].load(std::memory_order_relaxed)) return true;
        return false;
    }

    void runOnMainThread() override {
        delete retired_.exchange(nullptr);
        if (prepared_) rebuild();
    }

    void noteOn(int key, float velocity) override {
        if (current_ == nullptr || current_->sound == nullptr) return;
        const int low = params_.geti(kLowKey), high = params_.geti(kHighKey);
        if (key < std::min(low, high) || key > std::max(low, high)) return;

        int sounding = 0;
        for (const Voice& v : voices_) sounding += isHeld(v) ? 1 : 0;
        for (; sounding >= params_.geti(kVoices); --sounding) {
            // Make room by ending the oldest voice, preferring one that was already let go.
            Voice* oldest = nullptr;
            for (Voice& v : voices_)
                if (isHeld(v) && (oldest == nullptr || rank(v) < rank(*oldest))) oldest = &v;
            if (oldest != nullptr) oldest->envelope.cut();
        }
        Voice* free = &voices_[0];
        for (Voice& v : voices_)
            if (!v.envelope.active() || v.envelope.level() < free->envelope.level()) {
                free = &v;
                if (!v.envelope.active()) break;
            }
        *free = Voice();
        free->engine = current_.get();
        free->key = key;
        free->age = ++clock_;
        const float amount = params_.getf(kVelocity) * 0.01f;
        free->gain = 1.0f + amount * (velocity * velocity - 1.0f);
        free->position = current_->region.start;
        free->envelope.start();
    }

    void noteOff(int key) override {
        if (key >= 0 && params_.on(kWhole)) return;
        for (Voice& v : voices_)
            if (key < 0 || v.key == key) v.envelope.release();
    }

    void pitchBend(float semitones) override { bend_ = semitones; }

    void process(const AudioBlock& block) override {
        takeNewEngine();
        std::fill_n(block.out[0], block.frames, 0.0f);
        std::fill_n(block.out[1], block.frames, 0.0f);
        const EnvelopeShape shape = EnvelopeShape::make(params_.get(kAttack), params_.get(kDecay),
                                                        params_.gain(kSustain), params_.get(kRelease), sampleRate_);
        const double tuning = params_.get(kTranspose) + 0.01 * params_.get(kTune) + static_cast<double>(bend_);
        const double root = rootKey(params_, foundKey_.load(std::memory_order_relaxed));
        const bool follow = params_.on(kFollow);
        for (Voice& v : voices_)
            if (v.envelope.active()) play(v, block, shape, tuning + (follow ? v.key - root : 0.0));

        updateLevels();
        for (uint32_t i = 0; i < block.frames; ++i) {
            block.out[0][i] *= left_.next();
            block.out[1][i] *= right_.next();
        }
        // Old sounds are freed on the main thread, once no voice needs them any more.
        if (previous_ != nullptr && retired_.load(std::memory_order_acquire) == nullptr &&
            std::none_of(voices_.begin(), voices_.end(),
                         [this](const Voice& v) { return v.envelope.active() && v.engine == previous_.get(); }))
            retired_.store(previous_.release(), std::memory_order_release);

        for (int c = 0; c < 2; ++c)
            telemetry_.setMeter(static_cast<size_t>(c), meters_[c].process(block.out[c], block.frames));
        size_t shown = 0;
        for (const Voice& v : voices_)
            if (v.envelope.active() && v.engine == current_.get() && shown < kPlayheads)
                telemetry_.setMeter(kFirstPlayhead + shown++,
                                    static_cast<float>(v.position / static_cast<double>(v.engine->sound->frames())));
        for (; shown < kPlayheads; ++shown) telemetry_.setMeter(kFirstPlayhead + shown, -1.0f);
    }

private:
    // Changing one of these needs work on the main thread.
    static constexpr Id kShape[] = {kSound, kStart, kEnd, kLoop, kLoopStart, kLoopFade};

    static bool isHeld(const Voice& v) { return v.envelope.active() && v.envelope.stage() != Envelope::Stage::Cut; }
    static uint64_t rank(const Voice& v) {
        return v.age + (v.envelope.stage() == Envelope::Stage::Release ? 0 : uint64_t{1} << 62);
    }

    void stop() {
        for (Voice& v : voices_) v = Voice();
        for (PeakMeter& m : meters_) m.reset();
        for (size_t i = 0; i < kPlayheads; ++i) telemetry_.setMeter(kFirstPlayhead + i, -1.0f);
    }

    void updateLevels() {
        const float volume = params_.gain(kVolume), pan = params_.getf(kPan) * 0.01f;
        left_.setTarget(volume * std::min(1.0f, 1.0f - pan));
        right_.setTarget(volume * std::min(1.0f, 1.0f + pan));
    }

    void takeNewEngine() {
        if (previous_ != nullptr || incoming_.load(std::memory_order_acquire) == nullptr) return;
        previous_ = std::move(current_);
        current_.reset(incoming_.exchange(nullptr, std::memory_order_acq_rel));
        for (Voice& v : voices_) {
            if (!v.envelope.active()) continue;
            if (v.engine->sound != current_->sound) {
                v.envelope.cut();
                continue;
            }
            // The same sound with another loop: held notes follow at once, without a click.
            v.engine = current_.get();
            const Region& r = v.engine->region;
            v.ghost = v.position;
            v.ghostGain = 1.0f;
            if (v.position < r.end) continue;
            if (r.loop)
                v.position = r.loopStart + std::fmod(v.position - r.loopStart, r.end - r.loopStart);
            else
                v.envelope.cut();
        }
    }

    void play(Voice& v, const AudioBlock& block, const EnvelopeShape& shape, double semitones) {
        const PitchedSample& sound = *v.engine->sound;
        const Region& r = v.engine->region;
        const double step = std::exp2(semitones / 12.0) * sound.sampleRate() / sampleRate_;
        const PitchedSample::Speed speed = sound.speed(step);
        const double loopLength = r.end - r.loopStart, fadeStart = r.end - r.fade;
        // Cutting into a recording clicks, so its new edges are rounded off.
        const double edge = 0.002 * sound.sampleRate();
        const bool softStart = r.start > 0.0, softEnd = !r.loop && r.end < static_cast<double>(sound.frames());
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float envelope = v.envelope.next(shape);
            if (!v.envelope.active()) return;
            float left = 0.0f, right = 0.0f;
            sound.read(v.position, speed, left, right);
            if (r.loop && v.position > fadeStart) {
                const auto in = static_cast<float>((v.position - fadeStart) / r.fade), out = 1.0f - in;
                const float level = 1.0f / std::sqrt(in * in + out * out + 2.0f * v.engine->likeness * in * out);
                float nextLeft = 0.0f, nextRight = 0.0f;
                sound.read(v.position - loopLength, speed, nextLeft, nextRight);
                left = level * (out * left + in * nextLeft);
                right = level * (out * right + in * nextRight);
            }
            float gain = v.gain * envelope;
            if (softStart && v.position < r.start + edge)
                gain *= static_cast<float>(std::max(0.0, v.position - r.start) / edge);
            if (softEnd && v.position > r.end - edge)
                gain *= static_cast<float>(std::max(0.0, r.end - v.position) / edge);
            if (v.ghostGain > 0.0f) {
                float oldLeft = 0.0f, oldRight = 0.0f;
                sound.read(v.ghost, speed, oldLeft, oldRight);
                left += v.ghostGain * (oldLeft - left);
                right += v.ghostGain * (oldRight - right);
                v.ghost += step;
                v.ghostGain -= ghostStep_;
            }
            block.out[0][i] += gain * left;
            block.out[1][i] += gain * right;
            v.position += step;
            if (v.position < r.end) continue;
            if (r.loop)
                v.position = r.loopStart + std::fmod(v.position - r.end, loopLength);
            else if (v.envelope.stage() != Envelope::Stage::Cut) {
                v.envelope.reset();
                return;
            }
        }
    }

    // Main thread. Does nothing when the current settings are already in place.
    void rebuild() {
        builtRevision_.store(params_.textRevision(), std::memory_order_relaxed);
        bool changed = false;
        for (size_t i = 0; i < std::size(kShape); ++i) {
            const double value = params_.get(kShape[i]);
            changed |= built_[i].exchange(value, std::memory_order_relaxed) != value;
        }
        const int choice = static_cast<int>(built_[0].load(std::memory_order_relaxed));
        const std::string file = choice == 0 ? params_.text(kFileKey) : std::string();
        const std::string key = std::to_string(choice) + "|" + file;
        if (key == loadedKey_ && !changed) return;
        if (key != loadedKey_) {
            recording_ = loadRecording(choice, file);
            sound_ = recording_.audio.frames() > 0 ? std::make_shared<const PitchedSample>(recording_.audio) : nullptr;
            foundKey_.store(recording_.key, std::memory_order_relaxed);
            seconds_.store(sound_ != nullptr ? static_cast<double>(sound_->frames()) / sound_->sampleRate() : 0.0,
                           std::memory_order_relaxed);
            loadedKey_ = key;
        }
        auto engine = std::make_unique<Engine>();
        engine->sound = sound_;
        const AudioData& audio = recording_.audio;
        engine->region = regionOf(params_, audio.frames(), audio.sampleRate);
        Region& r = engine->region;
        if (r.loop) {
            alignLoop(audio, r);
            if (r.fade > 0.0)
                engine->likeness = static_cast<float>(
                    std::clamp(likeness(audio, static_cast<size_t>(r.end - r.fade),
                                        static_cast<size_t>(r.loopStart - r.fade), static_cast<size_t>(r.fade)),
                               0.0, 1.0));
        }
        delete incoming_.exchange(engine.release(), std::memory_order_acq_rel);
    }

    double sampleRate_ = 48000.0;
    std::atomic<bool> prepared_{false};
    // Main thread.
    Recording recording_;
    std::shared_ptr<const PitchedSample> sound_;
    std::string loadedKey_;
    // Handed over between threads.
    std::atomic<Engine*> incoming_{nullptr}, retired_{nullptr};
    std::array<std::atomic<double>, std::size(kShape)> built_{};
    std::atomic<uint32_t> builtRevision_{0};
    std::atomic<double> foundKey_{-1.0}, seconds_{0.0};
    // Audio thread.
    std::unique_ptr<Engine> current_, previous_;
    std::array<Voice, kSlots> voices_;
    uint64_t clock_ = 0;
    float bend_ = 0.0f, ghostStep_ = 1.0f;
    Smoothed left_, right_;
    PeakMeter meters_[2];
};

// The recording, with handles for its start, end and loop.
class SampleGraph final : public Graph {
public:
    float height() const override { return 130.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        if (shape_.empty()) {
            canvas.text(area.centerX(), area.centerY(), "Nothing loaded. Open a WAV, AIFF or FLAC file.", 12.0f,
                        theme::muted, Align::Center);
            return;
        }
        const Region r = regionOf(context.params, frames_, sampleRate_);
        const auto x = [&](double frame) {
            return area.x + area.w * static_cast<float>(frame / static_cast<double>(frames_));
        };
        if (r.loop) {
            canvas.fillRect({x(r.loopStart), area.y, x(r.end) - x(r.loopStart), area.h},
                            theme::accent.withAlpha(0.10f));
            // The part that fades back to the start of the loop.
            std::vector<Point> ramp = {{x(r.end - r.fade), area.bottom()}, {x(r.end), area.y}};
            if (r.fade > 0.0) canvas.fillToBase(ramp, area.bottom(), theme::accent.withAlpha(0.10f));
        }
        const float middle = area.centerY(), reach = 0.5f * area.h - 14.0f;
        const float column = area.w / static_cast<float>(shape_.size());
        for (size_t i = 0; i < shape_.size(); ++i) {
            const float size = std::max(0.5f, shape_[i] * reach);
            canvas.fillRect({area.x + static_cast<float>(i) * column, middle - size, column, 2.0f * size},
                            theme::level);
        }
        const Color outside = theme::panel.withAlpha(0.75f);
        canvas.fillRect({area.x, area.y, x(r.start) - area.x, area.h}, outside);
        canvas.fillRect({x(r.end), area.y, area.right() - x(r.end), area.h}, outside);
        for (size_t i = 0; i < kPlayheads; ++i) {
            const float at = context.telemetry.meter(kFirstPlayhead + i);
            if (at >= 0.0f && at <= 1.0f)
                canvas.fillRect({area.x + at * area.w - 0.5f, area.y, 1.0f, area.h}, theme::text);
        }
        for (const Id id : {kStart, kEnd, kLoopStart}) {
            if (id == kLoopStart && !r.loop) continue;
            const float at = std::clamp(x(id == kStart ? r.start
                                          : id == kEnd ? r.end
                                                       : r.loopStart),
                                        area.x + 1.0f, area.right() - 1.0f);
            canvas.fillRect({at - 1.0f, area.y, 2.0f, area.h}, theme::accent);
            canvas.fillRect({id == kEnd ? at - 8.0f : at, id == kLoopStart ? area.bottom() - 8.0f : area.y, 8.0f, 8.0f},
                            theme::accent);
        }
        ParamInfo time;
        time.unit = Unit::Seconds;
        time.max = 1000.0;
        const int root = static_cast<int>(std::lround(rootKey(context.params, key_)));
        const std::string label = "Root " + keyName(root) + ",  " + time.format((r.end - r.start) / sampleRate_);
        const float width = canvas.textWidth(label, 11.0f) + 8.0f;
        canvas.fillRect({area.right() - 6.0f - width, area.bottom() - 17.0f, width, 15.0f}, theme::panel);
        canvas.text(area.right() - 10.0f, area.bottom() - 9.0f, label, 11.0f, theme::muted, Align::Right);
    }

    void pointerDown(const Pointer& pointer, Rect area, GraphContext& context) override {
        dragging_ = 0;
        if (shape_.empty()) return;
        const Region r = regionOf(context.params, frames_, sampleRate_);
        float nearest = 10.0f;
        for (const Id id : {kStart, kEnd, kLoopStart}) {
            if (id == kLoopStart && !r.loop) continue;
            const double frame = id == kStart ? r.start : id == kEnd ? r.end : r.loopStart;
            const float at = area.x + area.w * static_cast<float>(frame / static_cast<double>(frames_));
            // Where two handles meet, the top half takes the start or the end and the bottom half the loop.
            const bool ownHalf = (pointer.position.y > area.centerY()) == (id == kLoopStart);
            const float distance = std::fabs(at - pointer.position.x) + (ownHalf ? 0.0f : 4.0f);
            if (distance >= nearest) continue;
            nearest = distance;
            dragging_ = id;
            target_ = 100.0 * frame / static_cast<double>(frames_);
        }
        if (dragging_ == 0) return;
        lastX_ = pointer.position.x;
        context.edits.beginEdit(dragging_);
        if (pointer.reset) {
            const int index = context.params.indexOf(dragging_);
            context.edits.changeParam(dragging_, context.params.info(static_cast<size_t>(index)).def);
        }
    }

    void pointerDrag(const Pointer& pointer, Rect area, GraphContext& context) override {
        if (dragging_ == 0) return;
        const double moved =
            static_cast<double>((pointer.position.x - lastX_) / area.w) * (pointer.fine ? 10.0 : 100.0);
        target_ = std::clamp(target_ + moved, 0.0, 100.0);
        lastX_ = pointer.position.x;
        context.edits.changeParam(dragging_, target_);
    }

    void pointerUp(GraphContext& context) override {
        if (dragging_ != 0) context.edits.endEdit(dragging_);
        dragging_ = 0;
    }

    bool tick(GraphContext& context) override {
        const int choice = context.params.geti(kSound);
        const std::string file = choice == 0 ? context.params.text(kFileKey) : std::string();
        const std::string key = std::to_string(choice) + "|" + file;
        bool playing = false;
        for (size_t i = 0; i < kPlayheads; ++i) playing |= context.telemetry.meter(kFirstPlayhead + i) >= 0.0f;
        const bool moving = playing || wasPlaying_;
        wasPlaying_ = playing;
        if (key == loaded_) return moving;
        loaded_ = key;
        shape_.clear();
        const Recording recording = loadRecording(choice, file);
        frames_ = recording.audio.frames();
        sampleRate_ = recording.audio.sampleRate;
        key_ = recording.key;
        if (frames_ == 0) return true;
        constexpr size_t kColumns = 360;
        shape_.assign(kColumns, 0.0f);
        float highest = 1e-9f;
        for (size_t i = 0; i < kColumns; ++i) {
            const size_t begin = i * frames_ / kColumns, end = std::max(begin + 1, (i + 1) * frames_ / kColumns);
            for (const std::vector<float>& channel : recording.audio.channels)
                for (size_t n = begin; n < std::min(end, channel.size()); ++n)
                    shape_[i] = std::max(shape_[i], std::fabs(channel[n]));
            highest = std::max(highest, shape_[i]);
        }
        for (float& v : shape_) v /= highest;
        return true;
    }

private:
    std::string loaded_ = "none";
    std::vector<float> shape_;
    size_t frames_ = 0;
    double sampleRate_ = 48000.0, target_ = 0.0;
    double key_ = -1.0;
    uint32_t dragging_ = 0;
    float lastX_ = 0.0f;
    bool wasPlaying_ = false;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.sampler";
        p.name = "Beleth Sampler";
        p.description = "Plays one recording across the keyboard";
        p.instrument = true;
        p.columns = 2;
        p.fileKey = kFileKey;
        p.fileLabel = "Use your own sound";
        p.fileParam = kSound;
        p.features = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SAMPLER};
        std::vector<std::string> names = {"Your file"};
        for (size_t i = 0; i < kBuiltInCount; ++i) names.push_back(kBuiltIn[i].name);
        ParamInfo root = integer(kRoot, "root", "Root key", -1, 127, -1, Unit::Key);
        p.params = {
            choice(kSound, "sound", "Sound", names, 1),
            root,
            integer(kTranspose, "transpose", "Transpose", -24, 24, 0, Unit::Semitones),
            linear(kTune, "tune", "Fine tune", -100.0, 100.0, 0.0, Unit::Cents),
            toggle(kFollow, "follow", "Follow the keys", true),
            toggle(kWhole, "whole", "Play to the end", false),
            percent(kStart, "start", "Start", 0.0, 100.0, 0.0),
            percent(kEnd, "end", "End", 0.0, 100.0, 100.0),
            toggle(kLoop, "loop", "Loop", false),
            percent(kLoopStart, "loop_start", "Loop start", 0.0, 100.0, 30.0),
            milliseconds(kLoopFade, "loop_fade", "Loop fade", 0.0, 2000.0, 100.0),
            milliseconds(kAttack, "attack", "Attack", 0.0, 5000.0, 0.0),
            milliseconds(kDecay, "decay", "Decay", 1.0, 10000.0, 1000.0),
            level(kSustain, "sustain", "Sustain", -60.0, 0.0, 0.0),
            milliseconds(kRelease, "release", "Release", 1.0, 10000.0, 200.0),
            percent(kVelocity, "velocity", "Velocity", 0.0, 100.0, 100.0),
            integer(kVoices, "voices", "Voices", 1, kMaxVoices, 16),
            keyNumber(kLowKey, "low_key", "Lowest key", 0),
            keyNumber(kHighKey, "high_key", "Highest key", 127),
            linear(kPan, "pan", "Balance", -100.0, 100.0, 0.0, Unit::None),
            level(kVolume, "volume", "Volume", -60.0, 12.0, -6.0),
        };
        p.presets = {
            {"Upright piano",
             "Short release, like felt dampers falling on the strings",
             {{"sound", "Piano"}, {"release", 250}, {"volume", -3}}},
            {"Harp",
             "Nothing stops the strings: they ring until they fade",
             {{"sound", "Harp"}, {"whole", 1}, {"volume", -3}}},
            {"Marimba",
             "Every hit rings out, however short the note",
             {{"sound", "Marimba"}, {"whole", 1}, {"volume", -4}}},
            {"Music box",
             "The glockenspiel, kept soft and short",
             {{"sound", "Glockenspiel"},
              {"attack", 1},
              {"decay", 900},
              {"sustain", -60},
              {"release", 600},
              {"volume", -5}}},
            {"Cello section",
             "Loops with a long fade, so the vibrato never stumbles",
             {{"sound", "Cellos"},
              {"loop", 1},
              {"loop_start", 35},
              {"end", 85},
              {"loop_fade", 1200},
              {"attack", 60},
              {"release", 450},
              {"volume", -10}}},
            {"Soft horns",
             "Slow in and out, for long held chords",
             {{"sound", "Horn"},
              {"loop", 1},
              {"loop_start", 35},
              {"end", 85},
              {"loop_fade", 1000},
              {"attack", 200},
              {"release", 700},
              {"volume", -10}}},
            {"Your drum",
             "Same pitch on every key, always to the end",
             {{"sound", "Your file"}, {"follow", 0}, {"whole", 1}, {"volume", 0}}},
            {"Your bass or lead",
             "One voice at a time, and the root key is found for you",
             {{"sound", "Your file"}, {"voices", 1}, {"release", 60}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<SamplerProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<SampleGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::sampler
