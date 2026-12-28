// SPDX-License-Identifier: MIT
// Convolution reverb. Comes with impulse responses and opens your own.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/audio_file.hpp"
#include "bsp/dsp/convolver.hpp"
#include "bsp/dsp/delay_line.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"
#include "impulses.hpp"

namespace bsp::convolver {

namespace {

enum Id : uint32_t { kImpulse = 1, kLength, kPreDelay, kWidth, kLowCut, kHighCut, kDry, kWet };
constexpr const char* kFileKey = "impulse_file";
constexpr double kMaxPreDelayMs = 250.0, kMaxSeconds = 15.0;

AudioData loadImpulse(int choice, const std::string& file) {
    AudioData data;
    if (choice > 0 && static_cast<size_t>(choice) <= kBuiltInImpulseCount) {
        const BuiltInImpulse& builtIn = kBuiltInImpulses[choice - 1];
        loadAudioMemory(builtIn.data, builtIn.size, data, kMaxSeconds);
    } else if (!file.empty()) {
        loadAudioFile(file, data, kMaxSeconds);
    }
    return data;
}

// Everything the audio thread needs for one impulse response.
struct Engine {
    std::vector<std::unique_ptr<Convolver>> convolvers;  // Left in, right in. Empty means silence.
    uint32_t frames = 0;

    void process(float left, float right, float& outLeft, float& outRight) {
        if (convolvers.empty()) return;
        outLeft = convolvers[0]->process(left);
        outRight = convolvers[1]->process(right);
    }
};

std::unique_ptr<Engine> buildEngine(const AudioData& impulse, double lengthPercent) {
    auto engine = std::make_unique<Engine>();
    if (impulse.frames() == 0) return engine;
    const auto frames =
        std::max<size_t>(1, static_cast<size_t>(static_cast<double>(impulse.frames()) * lengthPercent * 0.01));
    const size_t fade = frames < impulse.frames() ? std::max<size_t>(1, frames / 4) : 0;
    double loudest = 0.0;
    std::vector<std::vector<float>> sides;
    for (size_t c = 0; c < 2; ++c) {
        const std::vector<float>& source = impulse.channels[std::min(c, impulse.channels.size() - 1)];
        std::vector<float> side(source.begin(), source.begin() + static_cast<std::ptrdiff_t>(frames));
        for (size_t i = 0; i < fade; ++i) side[frames - 1 - i] *= static_cast<float>(i) / static_cast<float>(fade);
        double energy = 0.0;
        for (const float v : side) energy += static_cast<double>(v) * static_cast<double>(v);
        loudest = std::max(loudest, energy);
        sides.push_back(std::move(side));
    }
    if (loudest <= 0.0) return engine;
    // Every impulse response plays at the same loudness: white noise comes out as loud as it went in.
    const auto scale = static_cast<float>(1.0 / std::sqrt(loudest));
    for (std::vector<float>& side : sides) {
        for (float& v : side) v *= scale;
        engine->convolvers.push_back(std::make_unique<Convolver>(side));
    }
    engine->frames = static_cast<uint32_t>(frames);
    return engine;
}

class ConvolverProcessor final : public Processor {
public:
    using Processor::Processor;

    ~ConvolverProcessor() override {
        delete incoming_.load();
        delete retired_.load();
    }

    void prepare(double sampleRate, uint32_t) override {
        if (sampleRate != sampleRate_) loadedKey_.clear();
        sampleRate_ = sampleRate;
        for (DelayLine& line : preDelay_) line.prepare(msToSamples(kMaxPreDelayMs, sampleRate) + 1);
        filter_.prepare(sampleRate);
        for (Smoothed* s : {&dry_, &wet_, &width_}) s->prepare(sampleRate);
        preDelaySamples_.prepare(sampleRate, 60.0);
        fadeStep_ = static_cast<float>(1.0 / (0.05 * sampleRate));
        // Audio is stopped, so the new engine can be put in place directly.
        rebuild();
        if (Engine* ready = incoming_.exchange(nullptr)) current_.reset(ready);
        previous_.reset();
        prepared_ = true;
    }

    void reset() override {
        for (DelayLine& line : preDelay_) line.reset();
        filter_.reset();
        if (current_ != nullptr)
            for (auto& c : current_->convolvers) c->reset();
        fade_ = 1.0f;
        update();
        for (Smoothed* s : {&dry_, &wet_, &width_, &preDelaySamples_}) s->snap();
    }

    uint32_t tail() const override {
        return tailFrames_.load(std::memory_order_relaxed) + msToSamples(params_.get(kPreDelay), sampleRate_);
    }

    bool wantsMainThread() const override {
        return prepared_ && (params_.geti(kImpulse) != builtChoice_.load(std::memory_order_relaxed) ||
                             params_.get(kLength) != builtLength_.load(std::memory_order_relaxed) ||
                             params_.textRevision() != builtRevision_.load(std::memory_order_relaxed) ||
                             retired_.load(std::memory_order_relaxed) != nullptr);
    }

    void runOnMainThread() override {
        delete retired_.exchange(nullptr);
        if (prepared_) rebuild();
    }

    void process(const AudioBlock& block) override {
        update();
        // Swap engines only when the previous one has been handed back, and never free memory here.
        if (previous_ == nullptr && incoming_.load(std::memory_order_acquire) != nullptr) {
            previous_ = std::move(current_);
            current_.reset(incoming_.exchange(nullptr, std::memory_order_acq_rel));
            fade_ = 0.0f;
        }
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float dryLeft = block.in[0][i], dryRight = block.in[1][i];
            preDelay_[0].push(dryLeft);
            preDelay_[1].push(dryRight);
            const float wait = preDelaySamples_.next();
            float left = preDelay_[0].readInterpolated(wait), right = preDelay_[1].readInterpolated(wait);
            filter_.process(left, right);

            float wetLeft = 0.0f, wetRight = 0.0f;
            if (current_ != nullptr) current_->process(left, right, wetLeft, wetRight);
            if (fade_ < 1.0f) {
                float oldLeft = 0.0f, oldRight = 0.0f;
                if (previous_ != nullptr) previous_->process(left, right, oldLeft, oldRight);
                fade_ = std::min(1.0f, fade_ + fadeStep_);
                wetLeft = oldLeft + fade_ * (wetLeft - oldLeft);
                wetRight = oldRight + fade_ * (wetRight - oldRight);
            }
            const float mid = 0.5f * (wetLeft + wetRight), side = 0.5f * (wetLeft - wetRight) * width_.next();
            const float dry = dry_.next(), wet = wet_.next();
            block.out[0][i] = dry * dryLeft + wet * (mid + side);
            block.out[1][i] = dry * dryRight + wet * (mid - side);
        }
        if (fade_ >= 1.0f && previous_ != nullptr && retired_.load(std::memory_order_acquire) == nullptr)
            retired_.store(previous_.release(), std::memory_order_release);
    }

private:
    void update() {
        filter_.set(params_.get(kLowCut), params_.get(kHighCut));
        dry_.setTarget(params_.gain(kDry));
        wet_.setTarget(params_.gain(kWet));
        width_.setTarget(params_.getf(kWidth) * 0.01f);
        preDelaySamples_.setTarget(static_cast<float>(params_.get(kPreDelay) * 0.001 * sampleRate_));
    }

    // Main thread. Does nothing when the current settings are already loaded.
    void rebuild() {
        builtRevision_.store(params_.textRevision(), std::memory_order_relaxed);
        const int choice = params_.geti(kImpulse);
        const double length = params_.get(kLength);
        const std::string file = choice == 0 ? params_.text(kFileKey) : std::string();
        const std::string key = std::to_string(choice) + "|" + file;
        if (key == loadedKey_ && length == builtLength_.load(std::memory_order_relaxed)) return;
        if (key != loadedKey_) {
            impulse_ = resample(loadImpulse(choice, file), sampleRate_);
            loadedKey_ = key;
        }
        auto engine = buildEngine(impulse_, length);
        tailFrames_.store(engine->frames, std::memory_order_relaxed);
        builtChoice_.store(choice, std::memory_order_relaxed);
        builtLength_.store(length, std::memory_order_relaxed);
        delete incoming_.exchange(engine.release(), std::memory_order_acq_rel);
    }

    double sampleRate_ = 0.0;
    std::atomic<bool> prepared_{false};
    // Main thread.
    AudioData impulse_;
    std::string loadedKey_;
    // Handed over between threads.
    std::atomic<Engine*> incoming_{nullptr}, retired_{nullptr};
    std::atomic<int> builtChoice_{-1};
    std::atomic<double> builtLength_{-1.0};
    std::atomic<uint32_t> tailFrames_{0}, builtRevision_{0};
    // Audio thread.
    std::unique_ptr<Engine> current_, previous_;
    DelayLine preDelay_[2];
    BandLimiter filter_;
    float fade_ = 1.0f, fadeStep_ = 1.0f;
    Smoothed dry_, wet_, width_, preDelaySamples_;
};

// Loudness of the loaded impulse response over time.
class ImpulseGraph final : public Graph {
public:
    float height() const override { return 110.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        if (envelope_.empty()) {
            canvas.text(area.centerX(), area.centerY(), "No impulse response loaded. Open a WAV, AIFF or FLAC file.",
                        12.0f, theme::muted, Align::Center);
            return;
        }
        const DbScale scale{3.0f, -72.0f};
        scale.grid(canvas, area, 24.0f);
        const float shown = context.params.getf(kLength) * 0.01f;
        std::vector<Point> points;
        for (size_t i = 0; i < envelope_.size(); ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(envelope_.size() - 1);
            points.push_back({area.x + t * area.w, scale.y(area, envelope_[i])});
        }
        canvas.fillToBase(points, area.bottom(), theme::level.withAlpha(0.4f));
        canvas.polyline(points, theme::level, 1.2f);
        if (shown < 1.0f) {
            const float x = area.x + shown * area.w;
            canvas.fillRect({x, area.y, area.right() - x, area.h}, theme::panel.withAlpha(0.75f));
            canvas.fillRect({x - 1.0f, area.y, 2.0f, area.h}, theme::accent);
        }
        ParamInfo time;
        time.unit = Unit::Seconds;
        time.max = 1000.0;
        canvas.text(area.right() - 40.0f, area.y + 12.0f, time.format(seconds_ * static_cast<double>(shown)), 11.0f,
                    theme::text, Align::Right);
    }

    bool tick(GraphContext& context) override {
        const int choice = context.params.geti(kImpulse);
        const std::string file = choice == 0 ? context.params.text(kFileKey) : std::string();
        const std::string key = std::to_string(choice) + "|" + file;
        if (key == key_) return false;
        key_ = key;
        envelope_.clear();
        const AudioData data = loadImpulse(choice, file);
        if (data.frames() == 0) return true;
        seconds_ = static_cast<double>(data.frames()) / data.sampleRate;
        constexpr size_t kPoints = 300;
        float highest = 1e-9f;
        for (size_t i = 0; i < kPoints; ++i) {
            const size_t begin = i * data.frames() / kPoints,
                         end = std::max(begin + 1, (i + 1) * data.frames() / kPoints);
            float peak = 0.0f;
            for (const auto& channel : data.channels)
                for (size_t n = begin; n < std::min(end, channel.size()); ++n)
                    peak = std::max(peak, std::fabs(channel[n]));
            highest = std::max(highest, peak);
            envelope_.push_back(peak);
        }
        for (float& v : envelope_) v = gainToDb(v / highest);
        return true;
    }

private:
    std::string key_ = "none";
    std::vector<float> envelope_;
    double seconds_ = 0.0;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.convolver";
        p.name = "Beleth Convolver";
        p.description = "Zero-latency convolution reverb with built-in impulse responses";
        p.fileKey = kFileKey;
        p.fileLabel = "Use your own impulse response";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_REVERB};
        std::vector<std::string> names = {"Your file"};
        for (size_t i = 0; i < kBuiltInImpulseCount; ++i) names.push_back(kBuiltInImpulses[i].name);
        p.params = {
            choice(kImpulse, "impulse", "Space", names, 1),
            percent(kLength, "length", "Length", 5.0, 100.0, 100.0),
            milliseconds(kPreDelay, "predelay", "Pre-delay", 0.0, kMaxPreDelayMs, 0.0),
            percent(kWidth, "width", "Width", 0.0, 150.0, 100.0),
            hertz(kLowCut, "low_cut", "Low cut", 20.0, 2000.0, 20.0),
            hertz(kHighCut, "high_cut", "High cut", 500.0, 20000.0, 20000.0),
            level(kDry, "dry", "Dry", -60.0, 6.0, 0.0),
            level(kWet, "wet", "Wet", -60.0, 6.0, -12.0),
        };
        p.presets = {
            {"Natural room",
             "A real living space around a dry recording",
             {{"impulse", "Drawing room"}, {"low_cut", 100}, {"wet", -12}}},
            {"Small venue",
             "A band in a club; the short gap keeps the front clear",
             {{"impulse", "Club hall"}, {"predelay", 12}, {"low_cut", 150}, {"high_cut", 10000}, {"wet", -13}}},
            {"Choir in church",
             "Large and slow, for voices, strings and organ",
             {{"impulse", "Church"}, {"predelay", 20}, {"low_cut", 120}, {"wet", -10}}},
            {"Big drums",
             "A huge hall cut short, so the groove stays readable",
             {{"impulse", "Covered dock"}, {"length", 35}, {"low_cut", 120}, {"wet", -10}}},
            {"Concrete tunnel",
             "Dark and close, for sound design",
             {{"impulse", "Air raid shelter"}, {"low_cut", 80}, {"wet", -8}}},
            {"Guitar amp spring",
             "Spring reverb with the narrow range of an old amplifier",
             {{"impulse", "Spring"}, {"low_cut", 180}, {"high_cut", 5000}, {"wet", -11}}},
            {"Church on a send",
             "No dry sound, for an effects bus",
             {{"impulse", "Church"}, {"predelay", 20}, {"low_cut", 200}, {"dry", -60}, {"wet", 0}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<ConvolverProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<ImpulseGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::convolver
