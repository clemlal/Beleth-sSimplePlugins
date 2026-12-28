// SPDX-License-Identifier: MIT
// Eight-band equaliser with a draggable curve.
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/fft.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::eq {

namespace {

constexpr uint32_t kBands = 8;
constexpr uint32_t kChunk = 16;  // Filters are updated this often while a control moves.
enum Id : uint32_t { kOutput = 1 };
enum BandId : uint32_t { kOn, kType, kFrequency, kGain, kQ };
constexpr uint32_t bandParam(uint32_t band, BandId id) { return 100 * (band + 1) + id; }

enum Type { Bell, LowShelf, HighShelf, LowCut12, LowCut24, HighCut12, HighCut24, Notch, BandPass };
constexpr bool usesGain(int type) { return type <= HighShelf; }
constexpr bool isSteep(int type) { return type == LowCut24 || type == HighCut24; }

struct BandSettings {
    int type = Bell;
    double logFrequency = 0.0, gain = 0.0, logQ = 0.0;

    static BandSettings read(const ParamStore& params, uint32_t band) {
        return {params.geti(bandParam(band, kType)), std::log(params.get(bandParam(band, kFrequency))),
                params.get(bandParam(band, kGain)), std::log(params.get(bandParam(band, kQ)))};
    }

    // Steep cuts use two sections, spread so that Q = 0.71 gives a flat Butterworth response.
    std::array<SvfCoefficients, 2> coefficients(double sampleRate) const {
        const double f = std::exp(logFrequency), q = std::exp(logQ);
        const auto make = [&](FilterType t, double sectionQ) {
            return SvfCoefficients::make(t, f, sectionQ, gain, sampleRate);
        };
        constexpr double kFirst = 0.54119610, kSecond = 1.30656296;
        switch (type) {
            case LowShelf: return {make(FilterType::LowShelf, q), {}};
            case HighShelf: return {make(FilterType::HighShelf, q), {}};
            case LowCut12: return {make(FilterType::HighPass, q), {}};
            case HighCut12: return {make(FilterType::LowPass, q), {}};
            case LowCut24:
                return {make(FilterType::HighPass, kFirst), make(FilterType::HighPass, q / kButterworthQ * kSecond)};
            case HighCut24:
                return {make(FilterType::LowPass, kFirst), make(FilterType::LowPass, q / kButterworthQ * kSecond)};
            case Notch: return {make(FilterType::Notch, q), {}};
            case BandPass: return {make(FilterType::BandPass, q), {}};
            default: return {make(FilterType::Bell, q), {}};
        }
    }
};

double bandMagnitude(const ParamStore& params, uint32_t band, double hz, double sampleRate) {
    const BandSettings settings = BandSettings::read(params, band);
    const auto c = settings.coefficients(sampleRate);
    return c[0].magnitude(hz, sampleRate) * (isSteep(settings.type) ? c[1].magnitude(hz, sampleRate) : 1.0);
}

class Band {
public:
    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        glide_ = 1.0 - std::exp(-static_cast<double>(kChunk) / (0.01 * sampleRate));
        presence_.prepare(sampleRate);
    }
    void snap(const BandSettings& target, bool on) {
        current_ = target;
        coefficients_ = current_.coefficients(sampleRate_);
        presence_.setTarget(on ? 1.0f : 0.0f);
        presence_.snap();
        for (Svf& f : filters_) f.reset();
    }
    void process(const BandSettings& target, bool on, float* left, float* right, uint32_t frames) {
        presence_.setTarget(on ? 1.0f : 0.0f);
        if (!on && presence_.value() < 1e-4f) {
            current_ = target;
            coefficients_ = current_.coefficients(sampleRate_);
            for (Svf& f : filters_) f.reset();
            return;
        }
        glideTo(target);
        const bool steep = isSteep(current_.type);
        for (uint32_t i = 0; i < frames; ++i) {
            const float presence = presence_.next();
            float l = filters_[0].process(coefficients_[0], left[i]);
            float r = filters_[1].process(coefficients_[0], right[i]);
            if (steep) {
                l = filters_[2].process(coefficients_[1], l);
                r = filters_[3].process(coefficients_[1], r);
            }
            left[i] += presence * (l - left[i]);
            right[i] += presence * (r - right[i]);
        }
    }

private:
    void glideTo(const BandSettings& target) {
        const auto move = [this](double& value, double goal) {
            const double distance = goal - value;
            value = std::fabs(distance) < 1e-4 ? goal : value + glide_ * distance;
            return distance != 0.0;
        };
        bool moved = current_.type != target.type;
        current_.type = target.type;
        moved = move(current_.logFrequency, target.logFrequency) || moved;
        moved = move(current_.gain, target.gain) || moved;
        moved = move(current_.logQ, target.logQ) || moved;
        if (moved) coefficients_ = current_.coefficients(sampleRate_);
    }

    double sampleRate_ = 48000.0, glide_ = 1.0;
    BandSettings current_;
    std::array<SvfCoefficients, 2> coefficients_;
    std::array<Svf, 4> filters_;
    Smoothed presence_;
};

class EqProcessor final : public Processor {
public:
    using Processor::Processor;

    // Narrow bands ring for longer the lower they are.
    uint32_t tail() const override {
        double seconds = 0.0;
        for (uint32_t b = 0; b < kBands; ++b) {
            if (!isActive(b)) continue;
            const double boost = usesGain(params_.geti(bandParam(b, kType))) ? params_.get(bandParam(b, kGain)) : 0.0;
            const double q = params_.get(bandParam(b, kQ)) * std::pow(10.0, std::max(0.0, boost) / 40.0);
            seconds = std::max(seconds, std::log(1e4) * q / (kPi * params_.get(bandParam(b, kFrequency))));
        }
        return static_cast<uint32_t>(seconds * telemetry_.sampleRate());
    }

    void prepare(double sampleRate, uint32_t) override {
        for (Band& b : bands_) b.prepare(sampleRate);
        output_.prepare(sampleRate);
    }

    void reset() override {
        for (uint32_t b = 0; b < kBands; ++b) bands_[b].snap(BandSettings::read(params_, b), isActive(b));
        output_.setTarget(params_.gain(kOutput));
        output_.snap();
    }

    void process(const AudioBlock& block) override {
        output_.setTarget(params_.gain(kOutput));
        BandSettings targets[kBands];
        bool active[kBands];
        for (uint32_t b = 0; b < kBands; ++b) {
            targets[b] = BandSettings::read(params_, b);
            active[b] = isActive(b);
        }
        for (uint32_t start = 0; start < block.frames; start += kChunk) {
            const uint32_t frames = std::min(kChunk, block.frames - start);
            float left[kChunk], right[kChunk];
            std::copy_n(block.in[0] + start, frames, left);
            std::copy_n(block.in[1] + start, frames, right);
            for (uint32_t b = 0; b < kBands; ++b) bands_[b].process(targets[b], active[b], left, right, frames);
            for (uint32_t i = 0; i < frames; ++i) {
                const float gain = output_.next();
                block.out[0][start + i] = left[i] * gain;
                block.out[1][start + i] = right[i] * gain;
            }
        }
        telemetry_.pushScope(block.out[0], block.out[1], block.frames);
    }

private:
    // A flat bell or shelf costs nothing.
    bool isActive(uint32_t band) const {
        return params_.on(bandParam(band, kOn)) &&
               (!usesGain(params_.geti(bandParam(band, kType))) || params_.get(bandParam(band, kGain)) != 0.0);
    }

    Band bands_[kBands];
    Smoothed output_;
};

class EqGraph final : public Graph {
public:
    float height() const override { return 230.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const double sampleRate = context.telemetry.sampleRate();
        FrequencyScale::grid(canvas, area);
        kScale.grid(canvas, area, 6.0f);

        std::vector<Point> spectrum;
        for (float x = area.x; x <= area.right(); x += 2.0f) {
            const double hz = FrequencyScale::hz(area, x);
            const double bin = hz / sampleRate * kFftSize;
            const auto low = static_cast<size_t>(bin);
            if (low + 1 >= levels_.size()) break;
            const auto fraction = static_cast<float>(bin - static_cast<double>(low));
            const float db = levels_[low] + fraction * (levels_[low + 1] - levels_[low]);
            // Tilted by 3 dB per octave so that music looks level.
            const float tilted = db + 3.0f * static_cast<float>(std::log2(hz / 1000.0));
            spectrum.push_back({x, area.y + std::clamp((0.0f - tilted) / 84.0f, 0.0f, 1.0f) * area.h});
        }
        canvas.fillToBase(spectrum, area.bottom(), theme::level.withAlpha(0.3f));

        std::vector<Point> curve;
        for (float x = area.x; x <= area.right(); x += 2.0f) {
            double magnitude = context.params.gain(kOutput);
            for (uint32_t b = 0; b < kBands; ++b)
                if (context.params.on(bandParam(b, kOn)))
                    magnitude *= bandMagnitude(context.params, b, FrequencyScale::hz(area, x), sampleRate);
            curve.push_back({x, kScale.y(area, gainToDb(static_cast<float>(magnitude)))});
        }
        canvas.fillToBase(curve, kScale.y(area, 0.0f), theme::accent.withAlpha(0.12f));
        canvas.polyline(curve, theme::accent, 1.6f);

        for (uint32_t b = 0; b < kBands; ++b) {
            const bool on = context.params.on(bandParam(b, kOn)), selected = static_cast<int>(b) == context.page;
            const Point p = handle(context.params, b, area);
            if (selected) canvas.circle(p, 9.0f, theme::text);
            canvas.circle(p, 7.5f, on ? theme::accent : theme::track);
            canvas.text(p.x, p.y, std::to_string(b + 1), 9.5f, on ? theme::panel : theme::muted, Align::Center, true);
        }
    }

    void pointerDown(const Pointer& pointer, Rect area, GraphContext& context) override {
        dragging_ = -1;
        float nearest = 14.0f;
        for (uint32_t b = 0; b < kBands; ++b) {
            const Point p = handle(context.params, b, area);
            const float distance = std::hypot(p.x - pointer.position.x, p.y - pointer.position.y);
            if (distance < nearest) {
                nearest = distance;
                dragging_ = static_cast<int>(b);
            }
        }
        if (dragging_ < 0) return;
        context.page = dragging_;
        const auto band = static_cast<uint32_t>(dragging_);
        if (pointer.reset) {
            const bool on = context.params.on(bandParam(band, kOn));
            context.edits.beginEdit(bandParam(band, kOn));
            context.edits.changeParam(bandParam(band, kOn), on ? 0.0 : 1.0);
            context.edits.endEdit(bandParam(band, kOn));
            dragging_ = -1;
            return;
        }
        last_ = pointer.position;
        target_ = handle(context.params, band, area);
        for (const BandId id : {kFrequency, kGain}) context.edits.beginEdit(bandParam(band, id));
        if (!context.params.on(bandParam(band, kOn))) {
            context.edits.beginEdit(bandParam(band, kOn));
            context.edits.changeParam(bandParam(band, kOn), 1.0);
            context.edits.endEdit(bandParam(band, kOn));
        }
    }

    void pointerDrag(const Pointer& pointer, Rect area, GraphContext& context) override {
        if (dragging_ < 0) return;
        const auto band = static_cast<uint32_t>(dragging_);
        const float speed = pointer.fine ? 0.15f : 1.0f;
        target_.x = std::clamp(target_.x + (pointer.position.x - last_.x) * speed, area.x, area.right());
        target_.y = std::clamp(target_.y + (pointer.position.y - last_.y) * speed, area.y, area.bottom());
        last_ = pointer.position;
        context.edits.changeParam(bandParam(band, kFrequency), FrequencyScale::hz(area, target_.x));
        if (usesGain(context.params.geti(bandParam(band, kType)))) {
            const float t = (target_.y - area.y) / area.h;
            context.edits.changeParam(bandParam(band, kGain),
                                      static_cast<double>(kScale.top - t * (kScale.top - kScale.bottom)));
        }
    }

    void pointerUp(GraphContext& context) override {
        if (dragging_ >= 0)
            for (const BandId id : {kFrequency, kGain})
                context.edits.endEdit(bandParam(static_cast<uint32_t>(dragging_), id));
        dragging_ = -1;
    }

    // The wheel changes the width of the selected band.
    void wheel(const Pointer& pointer, float steps, Rect, GraphContext& context) override {
        const uint32_t id = bandParam(static_cast<uint32_t>(std::max(0, context.page)), kQ);
        context.edits.beginEdit(id);
        context.edits.changeParam(
            id, context.params.get(id) * std::pow(pointer.fine ? 1.01 : 1.08, static_cast<double>(steps)));
        context.edits.endEdit(id);
    }

    bool tick(GraphContext& context) override {
        std::vector<float> samples(kFftSize);
        context.telemetry.readScope(samples.data(), kFftSize);
        for (uint32_t i = 0; i < kFftSize; ++i)
            samples[i] *= 0.5f - 0.5f * static_cast<float>(std::cos(2.0 * kPi * i / kFftSize));
        std::vector<float> re(fft_.bins()), im(fft_.bins());
        fft_.forward(samples.data(), re.data(), im.data());
        bool moving = false;
        for (size_t i = 0; i < levels_.size(); ++i) {
            const float db = gainToDb(std::hypot(re[i], im[i]) * 4.0f / static_cast<float>(kFftSize));
            const float next = std::max({db, levels_[i] - 1.5f, -120.0f});
            moving = moving || std::fabs(next - levels_[i]) > 0.1f;
            levels_[i] = next;
        }
        return moving;
    }

private:
    static constexpr uint32_t kFftSize = 4096;
    static constexpr DbScale kScale{18.0f, -18.0f};

    static Point handle(const ParamStore& params, uint32_t band, Rect area) {
        const bool gain = usesGain(params.geti(bandParam(band, kType)));
        return {FrequencyScale::x(area, params.get(bandParam(band, kFrequency))),
                kScale.y(area, gain ? params.getf(bandParam(band, kGain)) : 0.0f)};
    }

    RealFft fft_{kFftSize};
    std::vector<float> levels_ = std::vector<float>(kFftSize / 2 + 1, -120.0f);
    int dragging_ = -1;
    Point last_, target_;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.eq";
        p.name = "Beleth EQ";
        p.description = "Eight-band equaliser with a draggable curve and spectrum";
        p.columns = 2;
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_EQUALIZER};
        const struct {
            bool on;
            Type type;
            double hz;
        } defaults[kBands] = {{false, LowCut12, 40},   {true, LowShelf, 100},    {true, Bell, 250},
                              {true, Bell, 700},       {true, Bell, 2000},       {true, Bell, 5000},
                              {true, HighShelf, 9000}, {false, HighCut12, 16000}};
        for (uint32_t b = 0; b < kBands; ++b) {
            const std::string number = std::to_string(b + 1);
            const auto id = [b](BandId i) { return bandParam(b, i); };
            for (ParamInfo param : {
                     toggle(id(kOn), "on", "On", defaults[b].on),
                     choice(id(kType), "type", "Shape",
                            {"Bell", "Low shelf", "High shelf", "Low cut 12 dB/oct", "Low cut 24 dB/oct",
                             "High cut 12 dB/oct", "High cut 24 dB/oct", "Notch", "Band pass"},
                            defaults[b].type),
                     hertz(id(kFrequency), "freq", "Frequency", 20.0, 20000.0, defaults[b].hz),
                     decibels(id(kGain), "gain", "Gain", -18.0, 18.0, 0.0),
                     logarithmic(id(kQ), "q", "Q", 0.1, 30.0, 0.71, Unit::None),
                 }) {
                param.key = "band" + number + "_" + param.key;
                p.params.push_back(onPage("Band " + number, param));
            }
        }
        p.params.push_back(decibels(kOutput, "output", "Output gain", -24.0, 24.0, 0.0));
        // Starting points: move the frequencies until they sit on the recording's own problem.
        const auto band = [](int number, const char* type, double hz, double gain, double q) {
            const std::string b = "band" + std::to_string(number);
            return std::vector<Setting>{
                {b + "_on", true}, {b + "_type", type}, {b + "_freq", hz}, {b + "_gain", gain}, {b + "_q", q}};
        };
        const auto curve = [](std::initializer_list<std::vector<Setting>> bands) {
            std::vector<Setting> all;
            for (const std::vector<Setting>& b : bands) all.insert(all.end(), b.begin(), b.end());
            return all;
        };
        // Q grows with the frequency, so every notch removes about the same few Hz.
        const auto hum = [&band](double mains) {
            std::vector<Setting> all;
            for (int n = 1; n <= static_cast<int>(kBands); ++n)
                for (const Setting& s : band(n, "Notch", mains * n, 0.0, std::min(30.0, 12.0 * n))) all.push_back(s);
            return all;
        };
        constexpr double kFlat = 0.71;  // Butterworth: the steepest cut without a bump.
        p.presets = {
            {"Voice", "Less rumble and boxiness, more clarity and air",
             curve({band(1, "Low cut 12 dB/oct", 80, 0, kFlat), band(3, "Bell", 300, -3, 1.2),
                    band(5, "Bell", 3500, 2, 0.8), band(7, "High shelf", 10000, 2, kFlat)})},
            {"Kick", "Weight at 60 Hz, less cardboard, more beater",
             curve({band(1, "Low cut 12 dB/oct", 30, 0, kFlat), band(2, "Bell", 60, 3, 1.0),
                    band(3, "Bell", 350, -5, 1.2), band(6, "Bell", 4000, 3, 1.0)})},
            {"Snare", "Body at 200 Hz, less ring, more crack",
             curve({band(1, "Low cut 12 dB/oct", 90, 0, kFlat), band(3, "Bell", 200, 2.5, 1.0),
                    band(4, "Bell", 550, -3, 2.0), band(6, "Bell", 5000, 3, 0.8)})},
            {"Bass", "Cleaner lows, plus harmonics that small speakers can play",
             curve({band(1, "Low cut 24 dB/oct", 30, 0, kFlat), band(2, "Bell", 80, 2, 0.9),
                    band(3, "Bell", 250, -3, 1.2), band(4, "Bell", 900, 2.5, 1.0)})},
            {"Acoustic guitar", "Tames the body resonance and opens the strings",
             curve({band(1, "Low cut 12 dB/oct", 90, 0, kFlat), band(3, "Bell", 200, -3, 1.4),
                    band(7, "High shelf", 9000, 2, kFlat)})},
            {"Electric guitar", "Leaves the bass to the bass and removes fizz",
             curve({band(1, "Low cut 12 dB/oct", 100, 0, kFlat), band(4, "Bell", 450, -2, 1.0),
                    band(5, "Bell", 2000, 1.5, 0.9), band(8, "High cut 12 dB/oct", 8000, 0, kFlat)})},
            {"Master, light touch", "One dB of weight and air, and nothing below 25 Hz",
             curve({band(1, "Low cut 12 dB/oct", 25, 0, kFlat), band(2, "Low shelf", 90, 1, kFlat),
                    band(7, "High shelf", 10000, 1, kFlat)})},
            {"Reverb send", "In front of a reverb: no mud below, no hiss above",
             curve({band(1, "Low cut 12 dB/oct", 600, 0, kFlat), band(8, "High cut 12 dB/oct", 8000, 0, kFlat)})},
            {"Telephone", "The 300 to 3400 Hz band of an analogue phone line",
             curve({band(1, "Low cut 24 dB/oct", 300, 0, kFlat), band(5, "Bell", 1800, 4, 1.0),
                    band(8, "High cut 24 dB/oct", 3400, 0, kFlat)})},
            {"Hum, 50 Hz mains", "Narrow notches on the hum and its overtones (Europe, Asia)", hum(50.0)},
            {"Hum, 60 Hz mains", "Narrow notches on the hum and its overtones (Americas)", hum(60.0)},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<EqProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<EqGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::eq
