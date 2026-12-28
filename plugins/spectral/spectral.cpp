// SPDX-License-Identifier: MIT
// Works on every frequency by itself: removes noise it has learned or found, or tames resonances.
// Noise: Y. Ephraim and D. Malah, "Speech Enhancement Using a Minimum Mean-Square Error Short-Time Spectral Amplitude
// Estimator", IEEE TASSP 32(6), 1984, and R. Martin, "Noise Power Spectral Density Estimation Based on Optimal
// Smoothing and Minimum Statistics", IEEE TSAP 9(5), 2001 (simplified).
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/dsp/stft.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::spectral {

namespace {

enum Id : uint32_t { kJob = 1, kLearn, kSensitivity, kReduction, kFrom, kTo, kQuality, kListen, kOutput };
enum Job { Learned, Steady, Resonances };
enum Curve : size_t { InputCurve, LimitCurve, GainCurve };
constexpr const char* kNoiseKey = "noise";
constexpr uint32_t kOverlap = 4;
constexpr float kQuiet = 1e-14f;
constexpr double kLowest = 20.0, kHighest = 20000.0;

float powerDb(float power) { return 10.0f * std::log10(power + 1e-16f); }
float dbToPower(float db) { return dbToGain(2.0f * db); }

uint32_t frameSize(int quality, double sampleRate) {
    uint32_t size = 1024u << quality;
    for (double rate = sampleRate; rate > 64000.0; rate *= 0.5) size *= 2;
    return size;
}

// The noise is stored with the session as one letter per frequency, with the sample rate and size it was learned at.
struct NoiseProfile {
    double sampleRate = 0.0;
    std::vector<float> power;  // Per bin, relative to white noise of unit level.

    static constexpr double kFloorDb = -160.0, kStepDb = 1.5;

    std::string toText() const {
        std::string text = std::to_string(static_cast<int>(sampleRate)) + ":";
        for (const float p : power) {
            const double db = 10.0 * std::log10(std::max(static_cast<double>(p), 1e-30));
            text +=
                static_cast<char>('!' + std::clamp(static_cast<int>(std::lround((db - kFloorDb) / kStepDb)), 0, 93));
        }
        return text;
    }
    static NoiseProfile fromText(const std::string& text) {
        NoiseProfile profile;
        const size_t colon = text.find(':');
        if (colon == std::string::npos || colon == 0 || colon > 7 || text.size() - colon < 3) return profile;
        for (size_t i = 0; i < colon; ++i) {
            if (text[i] < '0' || text[i] > '9') return NoiseProfile();
            profile.sampleRate = profile.sampleRate * 10.0 + (text[i] - '0');
        }
        if (profile.sampleRate < 1000.0) return NoiseProfile();
        for (size_t i = colon + 1; i < text.size(); ++i) {
            const double db = kFloorDb + kStepDb * std::clamp(text[i] - '!', 0, 93);
            profile.power.push_back(static_cast<float>(std::pow(10.0, db / 10.0)));
        }
        return profile;
    }
    // The same noise for another size or sample rate.
    std::vector<float> resampled(size_t bins, double rate) const {
        std::vector<float> result(bins, 0.0f);
        if (power.size() < 2) return result;
        for (size_t k = 0; k < bins; ++k) {
            const double hz = static_cast<double>(k) * rate * 0.5 / static_cast<double>(bins - 1);
            const double at = std::min(hz / (sampleRate * 0.5), 1.0) * static_cast<double>(power.size() - 1);
            const size_t low = std::min(static_cast<size_t>(at), power.size() - 2);
            const auto part = static_cast<float>(at - static_cast<double>(low));
            result[k] = power[low] + part * (power[low + 1] - power[low]);
        }
        return result;
    }
};

class SpectralProcessor final : public Processor {
public:
    using Processor::Processor;

    ~SpectralProcessor() override {
        delete incoming_.load();
        delete retired_.load();
    }

    void prepare(double sampleRate, uint32_t) override {
        prepared_ = false;
        sampleRate_ = sampleRate;
        stft_.prepare(latency(sampleRate), kOverlap);
        const size_t bins = stft_.bins();
        for (std::vector<float>* v :
             {&power_, &sum_, &smooth_, &lowest_, &lowestSoFar_, &noise_, &gain_, &clean_, &level_, &average_})
            v->assign(bins, 0.0f);
        learned_.assign(bins, 0.0f);
        learnedReady_ = false;
        const double hopMs = 1000.0 * stft_.hop() / sampleRate;
        const auto perHop = [hopMs](double ms) { return static_cast<float>(std::exp(-hopMs / ms)); };
        memory_ = perHop(250.0);
        smoothing_ = perHop(120.0);
        attack_ = 1.0f - perHop(8.0);
        release_ = 1.0f - perHop(70.0);
        hopsPerSearch_ = static_cast<uint32_t>(std::max(1.0, 750.0 / hopMs));
        // The graph shows the loudest bin of each narrow band.
        for (size_t i = 0; i <= Telemetry::kCurvePoints; ++i) {
            const double hz = 20.0 * std::pow(1000.0, static_cast<double>(i) / Telemetry::kCurvePoints);
            bandStart_[i] = std::min(bins, static_cast<size_t>(std::lround(hz / sampleRate * stft_.size())));
        }
        output_.prepare(sampleRate);
        delete retired_.exchange(nullptr);
        delete incoming_.exchange(nullptr);
        decoded_ = false;
        decodeText();
        if (std::vector<float>* ready = incoming_.exchange(nullptr)) profile_.reset(ready);
        prepared_ = true;
    }

    void reset() override {
        stft_.reset();
        for (std::vector<float>* v : {&power_, &smooth_, &noise_, &clean_, &level_})
            std::fill(v->begin(), v->end(), 0.0f);
        std::fill(gain_.begin(), gain_.end(), 1.0f);
        std::fill(lowest_.begin(), lowest_.end(), 1e30f);
        std::fill(lowestSoFar_.begin(), lowestSoFar_.end(), 1e30f);
        searchHops_ = 0;
        learning_ = false;
        learnedFrames_ = 0;
        output_.setTarget(params_.gain(kOutput));
        output_.snap();
    }

    uint32_t latency(double sampleRate) const override { return frameSize(params_.geti(kQuality), sampleRate); }
    uint32_t tail() const override { return stft_.size(); }

    bool wantsMainThread() const override {
        return prepared_ && (learnedReady_.load(std::memory_order_acquire) ||
                             params_.textRevision() != decodedRevision_.load(std::memory_order_relaxed) ||
                             retired_.load(std::memory_order_relaxed) != nullptr);
    }
    void runOnMainThread() override {
        delete retired_.exchange(nullptr);
        if (!prepared_) return;
        if (learnedReady_.load(std::memory_order_acquire)) {
            const NoiseProfile profile = {sampleRate_, learned_};
            learnedReady_.store(false, std::memory_order_release);
            params_.setText(kNoiseKey, profile.toText());
        }
        decodeText();
    }

    void process(const AudioBlock& block) override {
        if (incoming_.load(std::memory_order_acquire) != nullptr &&
            retired_.load(std::memory_order_acquire) == nullptr) {
            retired_.store(profile_.release(), std::memory_order_release);
            profile_.reset(incoming_.exchange(nullptr, std::memory_order_acq_rel));
        }
        output_.setTarget(params_.gain(kOutput));
        for (uint32_t i = 0; i < block.frames; ++i) {
            float left = block.in[0][i], right = block.in[1][i];
            stft_.process(left, right, [this](std::array<Spectrum, 2>& spectra) { frame(spectra); });
            const float output = output_.next();
            block.out[0][i] = output * left;
            block.out[1][i] = output * right;
        }
    }

private:
    void decodeText() {
        decodedRevision_.store(params_.textRevision(), std::memory_order_relaxed);
        const std::string text = params_.text(kNoiseKey);
        if (decoded_ && text == decodedText_) return;
        decoded_ = true;
        decodedText_ = text;
        auto profile =
            std::make_unique<std::vector<float>>(NoiseProfile::fromText(text).resampled(stft_.bins(), sampleRate_));
        delete incoming_.exchange(profile.release(), std::memory_order_acq_rel);
    }

    void frame(std::array<Spectrum, 2>& spectra) {
        const size_t bins = stft_.bins();
        const auto unit = static_cast<float>(1.0 / stft_.noisePower());
        // Both sides share one decision, which keeps the stereo image still.
        for (size_t k = 0; k < bins; ++k) power_[k] = 0.5f * unit * (spectra[0].power(k) + spectra[1].power(k));
        learn();

        const auto job = static_cast<Job>(params_.geti(kJob));
        if (job != lastJob_) std::fill(clean_.begin(), clean_.end(), 0.0f);
        lastJob_ = job;
        if (job == Resonances)
            tameResonances();
        else
            removeNoise(job);

        // The ends of the range mean no limit.
        const double low = params_.get(kFrom) <= kLowest ? 0.0 : params_.get(kFrom);
        const double high = params_.get(kTo) >= kHighest ? sampleRate_ : params_.get(kTo);
        const double hzPerBin = sampleRate_ / stft_.size();
        const bool listen = params_.on(kListen);
        for (size_t k = 0; k < bins; ++k) {
            const double hz = static_cast<double>(k) * hzPerBin;
            if (hz < low || hz > high) gain_[k] = 1.0f;
            const float g = listen ? 1.0f - gain_[k] : gain_[k];
            for (Spectrum& s : spectra) {
                s.re[k] *= g;
                s.im[k] *= g;
            }
        }
        show();
    }

    void learn() {
        const bool on = params_.on(kLearn);
        if (on && !learning_) {
            std::fill(average_.begin(), average_.end(), 0.0f);
            learnedFrames_ = 0;
        }
        if (on) {
            ++learnedFrames_;
            for (size_t k = 0; k < average_.size(); ++k)
                average_[k] += (power_[k] - average_[k]) / static_cast<float>(learnedFrames_);
        }
        // Silence teaches nothing, so it does not replace what is there.
        const bool finished = !on && learnedFrames_ > 0 && *std::max_element(average_.begin(), average_.end()) > 1e-13f;
        if (finished && !learnedReady_.load(std::memory_order_acquire)) {
            std::copy(average_.begin(), average_.end(), learned_.begin());
            learnedReady_.store(true, std::memory_order_release);
            learnedFrames_ = 0;
        }
        learning_ = on;
    }

    // Follows the quietest level of the last one to two seconds. That is lower than the average of the noise, by a
    // factor that depends on the smoothing and was measured with white noise.
    void searchNoise() {
        constexpr float kLowestToAverage = 1.75f;
        const bool next = ++searchHops_ >= hopsPerSearch_;
        if (next) searchHops_ = 0;
        for (size_t k = 0; k < power_.size(); ++k) {
            smooth_[k] = power_[k] + smoothing_ * (smooth_[k] - power_[k]);
            lowestSoFar_[k] = std::min(lowestSoFar_[k], smooth_[k]);
            noise_[k] = kLowestToAverage * std::min(lowest_[k], lowestSoFar_[k]);
            if (next) lowest_[k] = std::exchange(lowestSoFar_[k], smooth_[k]);
        }
    }

    void removeNoise(Job job) {
        searchNoise();
        const float lift = dbToPower(params_.getf(kSensitivity) + 1.5f);
        const float floor = dbToGain(-params_.getf(kReduction));
        for (size_t k = 0; k < power_.size(); ++k) {
            const float noise = lift * (job == Steady         ? noise_[k]
                                        : learning_           ? average_[k]
                                        : profile_ != nullptr ? (*profile_)[k]
                                                              : 0.0f);
            level_[k] = noise;
            if (noise <= kQuiet) {
                gain_[k] = 1.0f;
                clean_[k] = power_[k];
                continue;
            }
            // How far the sound is above the noise, mostly judged by the frame before. That hides the short random
            // peaks that would be left over as "musical noise".
            const float now = power_[k] / noise;
            const float ratio = memory_ * clean_[k] / noise + (1.0f - memory_) * std::max(0.0f, now - 1.0f);
            const float gain = ratio / (1.0f + ratio);
            clean_[k] = gain * gain * power_[k];
            gain_[k] = std::max(floor, gain);
        }
    }

    // Turns down what sticks out from its surroundings, half an octave to each side.
    void tameResonances() {
        const size_t bins = power_.size();
        float sum = 0.0f;
        for (size_t k = 0; k < bins; ++k) {
            smooth_[k] = power_[k] + smoothing_ * (smooth_[k] - power_[k]);
            sum += powerDb(smooth_[k]);
            sum_[k] = sum;
        }
        const float above = 9.0f - params_.getf(kSensitivity), most = params_.getf(kReduction);
        for (size_t k = 1; k < bins; ++k) {
            const auto low = static_cast<size_t>(static_cast<double>(k) * 0.707);
            const size_t high = std::min(bins - 1, static_cast<size_t>(static_cast<double>(k) * 1.414) + 2);
            const float limit = (sum_[high] - sum_[low]) / static_cast<float>(high - low) + above;
            level_[k] = dbToPower(limit);
            clean_[k] = std::clamp(powerDb(smooth_[k]) - limit, 0.0f, most);
        }
        for (size_t k = 1; k < bins; ++k) {
            // One tone fills three bins or more, which have to move together.
            const float wanted = -std::max({clean_[k - 1], clean_[k], clean_[std::min(k + 1, bins - 1)]});
            const float now = gainToDb(gain_[k]);
            gain_[k] = dbToGain(now + (wanted < now ? attack_ : release_) * (wanted - now));
        }
    }

    void show() {
        for (size_t i = 0; i < Telemetry::kCurvePoints; ++i) {
            const size_t begin = std::min(bandStart_[i], power_.size() - 1),
                         end = std::max(begin + 1, bandStart_[i + 1]);
            float loudest = 0.0f, limit = 0.0f, gain = 1.0f;
            for (size_t k = begin; k < end; ++k) {
                loudest = std::max(loudest, power_[k]);
                limit = std::max(limit, level_[k]);
                gain = std::min(gain, gain_[k]);
            }
            const float old = telemetry_.curve(InputCurve, i), now = powerDb(loudest);
            telemetry_.setCurve(InputCurve, i, now > old || old == 0.0f ? now : old + 0.25f * (now - old));
            telemetry_.setCurve(LimitCurve, i, powerDb(limit));
            telemetry_.setCurve(GainCurve, i, gainToDb(gain));
        }
    }

    double sampleRate_ = 48000.0;
    StereoStft stft_;
    // Per bin. `level_` is what the sound is compared to.
    std::vector<float> power_, sum_, smooth_, lowest_, lowestSoFar_, noise_, gain_, clean_, level_, average_;
    float memory_ = 0.0f, smoothing_ = 0.0f, attack_ = 1.0f, release_ = 1.0f;
    uint32_t hopsPerSearch_ = 1, searchHops_ = 0, learnedFrames_ = 0;
    bool learning_ = false;
    Job lastJob_ = Learned;
    size_t bandStart_[Telemetry::kCurvePoints + 1] = {};
    std::unique_ptr<std::vector<float>> profile_;
    Smoothed output_;
    // Handed over between threads.
    std::atomic<bool> prepared_{false}, learnedReady_{false};
    std::vector<float> learned_;
    std::atomic<std::vector<float>*> incoming_{nullptr}, retired_{nullptr};
    std::atomic<uint32_t> decodedRevision_{0};
    // Main thread.
    std::string decodedText_;
    bool decoded_ = false;
};

// The sound, what it is compared to, and how much is taken away.
class SpectralGraph final : public Graph {
public:
    float height() const override { return 170.0f; }
    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const DbScale scale{24.0f, -96.0f};
        FrequencyScale::grid(canvas, area);
        scale.grid(canvas, area, 24.0f);
        std::vector<Point> input, limit, change;
        bool anyLimit = false;
        for (size_t i = 0; i < Telemetry::kCurvePoints; ++i) {
            const float x = area.x + area.w * (static_cast<float>(i) + 0.5f) / Telemetry::kCurvePoints;
            const float sound = context.telemetry.curve(InputCurve, i),
                        against = context.telemetry.curve(LimitCurve, i);
            input.push_back({x, scale.y(area, sound == 0.0f ? -200.0f : sound)});
            limit.push_back({x, scale.y(area, against)});
            anyLimit = anyLimit || (against < 0.0f && against > -150.0f);
            change.push_back({x, area.y + 4.0f - context.telemetry.curve(GainCurve, i) * area.h / 60.0f});
        }
        canvas.fillToBase(input, area.bottom(), theme::level.withAlpha(0.35f));
        if (anyLimit) canvas.polyline(limit, theme::text, 1.0f);
        canvas.fillToBase(change, area.y, theme::accent.withAlpha(0.15f));
        canvas.polyline(change, theme::accent, 1.5f);
        if (context.params.on(kLearn))
            canvas.text(area.centerX(), area.centerY(), "Learning. Play only the noise, then switch this off.", 12.0f,
                        theme::text, Align::Center);
        else if (context.params.geti(kJob) == Learned && context.params.text(kNoiseKey).empty())
            canvas.text(area.centerX(), area.centerY(),
                        "No noise learned yet. Play only the noise and switch on Learn.", 12.0f, theme::text,
                        Align::Center);
    }
    bool tick(GraphContext& context) override {
        float sum = 0.0f;
        for (size_t i = 0; i < Telemetry::kCurvePoints; i += 3)
            sum += context.telemetry.curve(InputCurve, i) + context.telemetry.curve(GainCurve, i);
        return std::exchange(shown_, sum) != sum;
    }

private:
    float shown_ = 0.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.spectral";
        p.name = "Beleth Spectral";
        p.description = "Removes noise and resonances, frequency by frequency";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_RESTORATION};
        p.params = {
            choice(kJob, "job", "Remove", {"Learned noise", "Steady noise", "Resonances"}, Learned),
            toggle(kLearn, "learn", "Learn", false),
            decibels(kSensitivity, "sensitivity", "Sensitivity", -12.0, 12.0, 0.0),
            decibels(kReduction, "reduction", "At most", 0.0, 40.0, 12.0),
            hertz(kFrom, "from", "From", kLowest, kHighest, kLowest),
            hertz(kTo, "to", "To", kLowest, kHighest, kHighest),
            choice(kQuality, "quality", "Detail", {"Fast", "Normal", "Fine"}, 1),
            toggle(kListen, "listen", "Hear removed", false),
            decibels(kOutput, "output", "Output", -12.0, 12.0, 0.0),
        };
        // Taking everything away sounds worse than the noise. 10 to 15 dB is usually enough to stop hearing it.
        p.presets = {
            {"Room noise", "Learn a second of the empty room first", {{"job", "Learned noise"}, {"reduction", 12}}},
            {"Hum and buzz",
             "Learn it first. Fine enough to leave what lies between the harmonics",
             {{"job", "Learned noise"}, {"reduction", 24}, {"quality", "Fine"}, {"to", 5000}}},
            {"Speech over a fan",
             "Finds steady noise by itself, in the pauses of the voice",
             {{"job", "Steady noise"}, {"reduction", 14}, {"sensitivity", 1}}},
            {"Tape hiss",
             "Works above 2 kHz only, where hiss lives",
             {{"job", "Steady noise"}, {"reduction", 10}, {"from", 2000}}},
            {"Harsh vocal",
             "Holds back sharp tones between 2 and 8 kHz as they appear",
             {{"job", "Resonances"}, {"reduction", 8}, {"from", 2000}, {"to", 8000}, {"quality", "Fast"}}},
            {"Ringing drums",
             "Turns down the long notes of drum shells",
             {{"job", "Resonances"}, {"reduction", 12}, {"from", 80}, {"to", 2000}, {"sensitivity", 2}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<SpectralProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<SpectralGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::spectral
