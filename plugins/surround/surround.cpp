// SPDX-License-Identifier: MIT
// Places a stereo sound anywhere in a surround layout, or lets it circle around the listener.
// Panning: V. Pulkki, "Virtual Sound Source Positioning Using Vector Base Amplitude Panning", J. Audio Eng. Soc. 45(6),
// 1997. Speaker positions: Recommendations ITU-R BS.775 and BS.2051.
#include <clap/ext/surround.h>
#include <clap/plugin-features.h>

#include "bsp/core/plugin.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"

namespace bsp::surround {

namespace {

enum Id : uint32_t { kDirection = 1, kWidth, kDistance, kHeight, kSpin, kCentre, kLfe, kVolume };
constexpr size_t kMaxSpeakers = AudioBlock::kMaxOutputs;
constexpr size_t kAngleMeter = kMaxSpeakers;
constexpr uint32_t kGrid = 32;  // Samples between two looks at where the sound is.

struct Speaker {
    uint8_t id;
    const char* name;
    double angle;  // Degrees, clockwise from the front.
    bool high;
};

const std::vector<SpeakerLayout>& layouts() {
    static const std::vector<SpeakerLayout> all = {
        {"Stereo", {CLAP_SURROUND_FL, CLAP_SURROUND_FR}},
        {"Quad", {CLAP_SURROUND_FL, CLAP_SURROUND_FR, CLAP_SURROUND_BL, CLAP_SURROUND_BR}},
        {"5.1",
         {CLAP_SURROUND_FL, CLAP_SURROUND_FR, CLAP_SURROUND_FC, CLAP_SURROUND_LFE, CLAP_SURROUND_BL, CLAP_SURROUND_BR}},
        {"7.1",
         {CLAP_SURROUND_FL, CLAP_SURROUND_FR, CLAP_SURROUND_FC, CLAP_SURROUND_LFE, CLAP_SURROUND_BL, CLAP_SURROUND_BR,
          CLAP_SURROUND_SL, CLAP_SURROUND_SR}},
        {"7.1.4",
         {CLAP_SURROUND_FL, CLAP_SURROUND_FR, CLAP_SURROUND_FC, CLAP_SURROUND_LFE, CLAP_SURROUND_BL, CLAP_SURROUND_BR,
          CLAP_SURROUND_SL, CLAP_SURROUND_SR, CLAP_SURROUND_TFL, CLAP_SURROUND_TFR, CLAP_SURROUND_TBL,
          CLAP_SURROUND_TBR}},
    };
    return all;
}

std::vector<Speaker> speakersOf(size_t layout) {
    const std::vector<uint8_t>& ids = layouts()[std::min(layout, layouts().size() - 1)].speakers;
    const bool quad = ids.size() == 4, sides = ids.size() >= 8;
    std::vector<Speaker> speakers;
    for (const uint8_t id : ids) {
        const double front = quad ? 45.0 : 30.0, back = quad || sides ? 135.0 : 110.0;
        switch (id) {
            case CLAP_SURROUND_FL: speakers.push_back({id, "L", -front, false}); break;
            case CLAP_SURROUND_FR: speakers.push_back({id, "R", front, false}); break;
            case CLAP_SURROUND_FC: speakers.push_back({id, "C", 0.0, false}); break;
            case CLAP_SURROUND_LFE: speakers.push_back({id, "LFE", 0.0, false}); break;
            case CLAP_SURROUND_BL: speakers.push_back({id, sides ? "Lb" : "Ls", -back, false}); break;
            case CLAP_SURROUND_BR: speakers.push_back({id, sides ? "Rb" : "Rs", back, false}); break;
            case CLAP_SURROUND_SL: speakers.push_back({id, "Ls", -90.0, false}); break;
            case CLAP_SURROUND_SR: speakers.push_back({id, "Rs", 90.0, false}); break;
            case CLAP_SURROUND_TFL: speakers.push_back({id, "Tfl", -45.0, true}); break;
            case CLAP_SURROUND_TFR: speakers.push_back({id, "Tfr", 45.0, true}); break;
            case CLAP_SURROUND_TBL: speakers.push_back({id, "Tbl", -135.0, true}); break;
            default: speakers.push_back({id, "Tbr", 135.0, true}); break;
        }
    }
    return speakers;
}

// -180 up to 180.
double wrapped(double degrees) {
    const double turns = degrees / 360.0 + 0.5;
    return (turns - std::floor(turns)) * 360.0 - 180.0;
}

// Works out how strongly each speaker plays a sound from some direction. The powers always add up to 1.
class Panner {
public:
    void prepare(size_t layout) {
        speakers_ = speakersOf(layout);
        for (int kind = 0; kind < 3; ++kind) {
            Ring& ring = rings_[kind];
            ring.count = 0;
            for (size_t s = 0; s < speakers_.size(); ++s) {
                const Speaker& speaker = speakers_[s];
                if (speaker.id == CLAP_SURROUND_LFE || speaker.high != (kind == kTop)) continue;
                if (kind == kNoCentre && speaker.id == CLAP_SURROUND_FC) continue;
                ring.speaker[ring.count++] = s;
            }
            std::sort(ring.speaker, ring.speaker + ring.count,
                      [this](size_t a, size_t b) { return speakers_[a].angle < speakers_[b].angle; });
        }
    }
    size_t size() const { return speakers_.size(); }
    bool hasHeight() const { return rings_[kTop].count > 0; }
    int lfe() const {
        for (size_t s = 0; s < speakers_.size(); ++s)
            if (speakers_[s].id == CLAP_SURROUND_LFE) return static_cast<int>(s);
        return -1;
    }

    void gains(double angle, double distance, double height, double centre, float* out) const {
        double power[kMaxSpeakers] = {};
        const double high = hasHeight() ? std::pow(std::sin(0.5 * kPi * height), 2.0) : 0.0;
        around(rings_[kWithCentre], angle, distance, (1.0 - high) * centre, power);
        around(rings_[kNoCentre], angle, distance, (1.0 - high) * (1.0 - centre), power);
        around(rings_[kTop], angle, distance, high, power);
        for (size_t s = 0; s < speakers_.size(); ++s) out[s] = static_cast<float>(std::sqrt(power[s]));
    }

private:
    enum Kind { kWithCentre, kNoCentre, kTop };
    struct Ring {
        size_t speaker[kMaxSpeakers] = {}, count = 0;  // From left to right.
    };

    void around(const Ring& ring, double angle, double distance, double share, double* power) const {
        if (share <= 0.0 || ring.count == 0) return;
        // Towards the middle of the room, every speaker takes over a part.
        for (size_t i = 0; i < ring.count; ++i)
            power[ring.speaker[i]] += share * (1.0 - distance) / static_cast<double>(ring.count);
        share *= distance;
        angle = wrapped(angle);
        if (ring.count == 2) {
            // Plain stereo has no back: what is behind is heard on its own side in front.
            const double edge = speakers_[ring.speaker[1]].angle;
            if (std::fabs(angle) > 90.0) angle = (angle > 0.0 ? 180.0 : -180.0) - angle;
            angle = std::clamp(angle, -edge, edge);
        }
        for (size_t i = 0; i < ring.count; ++i) {
            const size_t a = ring.speaker[i], b = ring.speaker[(i + 1) % ring.count];
            const double from = speakers_[a].angle;
            const double gap = i + 1 < ring.count ? speakers_[b].angle - from : speakers_[b].angle + 360.0 - from;
            double past = angle - from;
            if (past < 0.0) past += 360.0;
            if (past > gap) continue;
            // The two speakers around the sound, in the only proportion that points exactly at it.
            const double first = std::sin((gap - past) * kPi / 180.0), second = std::sin(past * kPi / 180.0);
            const double sum = first * first + second * second;
            power[a] += share * first * first / sum;
            power[b] += share * second * second / sum;
            return;
        }
    }

    std::vector<Speaker> speakers_;
    Ring rings_[3];
};

class SurroundProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t) override {
        sampleRate_ = sampleRate;
        panner_.prepare(telemetry_.outputLayout());
        for (auto& side : gains_)
            for (Smoothed& g : side) g.prepare(sampleRate, 5.0);
        for (Smoothed* s : {&lfe_, &volume_}) s->prepare(sampleRate);
        for (PeakMeter& m : meters_) m.prepare(sampleRate);
        lowPass_ = SvfCoefficients::make(FilterType::LowPass, 120.0, kButterworthQ, 0.0, sampleRate);
    }

    void reset() override {
        turned_ = 0.0;
        sinceLook_ = 0;
        for (Svf& f : low_) f.reset();
        look();
        for (auto& side : gains_)
            for (Smoothed& g : side) g.snap();
        update();
        lfe_.snap();
        volume_.snap();
        for (PeakMeter& m : meters_) m.reset();
        for (size_t s = 0; s < kMaxSpeakers; ++s) telemetry_.setMeter(s, 0.0f);
    }

    void process(const AudioBlock& block) override {
        update();
        const size_t speakers = panner_.size();
        const int lfe = panner_.lfe();
        for (uint32_t i = 0; i < block.frames; ++i) {
            if (sinceLook_ == 0) look();
            sinceLook_ = (sinceLook_ + 1) % kGrid;
            const float left = block.in[0][i], right = block.in[1][i], volume = volume_.next();
            for (size_t s = 0; s < speakers; ++s)
                block.out[s][i] = volume * (gains_[0][s].next() * left + gains_[1][s].next() * right);
            if (lfe >= 0) {
                const float low = low_[1].process(lowPass_, low_[0].process(lowPass_, 0.5f * (left + right)));
                block.out[lfe][i] = volume * lfe_.next() * low;
            }
        }
        for (size_t s = 0; s < speakers; ++s) telemetry_.setMeter(s, meters_[s].process(block.out[s], block.frames));
        telemetry_.setMeter(kAngleMeter, static_cast<float>(angle_));
    }

private:
    void update() {
        lfe_.setTarget(params_.gain(kLfe));
        volume_.setTarget(params_.gain(kVolume));
    }

    // Finds where the sound is now.
    void look() {
        const double spin = params_.get(kSpin);
        // Standing still means standing where the control says.
        turned_ = spin == 0.0 ? 0.0 : wrapped(turned_ + 360.0 * spin * kGrid / sampleRate_);
        angle_ = wrapped(params_.get(kDirection) + turned_);
        const double half = 0.5 * params_.get(kWidth), distance = params_.get(kDistance) * 0.01;
        for (int side = 0; side < 2; ++side) {
            float gains[kMaxSpeakers] = {};
            panner_.gains(angle_ + (side == 0 ? -half : half), distance, params_.get(kHeight) * 0.01,
                          params_.get(kCentre) * 0.01, gains);
            for (size_t s = 0; s < kMaxSpeakers; ++s) gains_[side][s].setTarget(gains[s]);
        }
    }

    double sampleRate_ = 48000.0, turned_ = 0.0, angle_ = 0.0;
    uint32_t sinceLook_ = 0;
    Panner panner_;
    std::array<Smoothed, kMaxSpeakers> gains_[2];
    Smoothed lfe_, volume_;
    SvfCoefficients lowPass_;
    Svf low_[2];
    std::array<PeakMeter, kMaxSpeakers> meters_;
};

// The room from above. Drag to move the sound.
class RoomGraph final : public Graph {
public:
    float height() const override { return 230.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const Point middle{area.centerX(), area.centerY()};
        const float radius = reach(area);
        canvas.circle(middle, radius, theme::grid);
        canvas.circle(middle, radius - 1.0f, theme::panel);
        canvas.circle(middle, 3.0f, theme::track);
        canvas.text(middle.x, middle.y + 12.0f, "You", 10.0f, theme::muted, Align::Center);

        const size_t layout = context.telemetry.outputLayout();
        const std::vector<Speaker> speakers = speakersOf(layout);
        for (size_t s = 0; s < speakers.size(); ++s) {
            const Speaker& speaker = speakers[s];
            const bool lfe = speaker.id == CLAP_SURROUND_LFE;
            const Point at = lfe ? Point{area.right() - 30.0f, area.bottom() - 26.0f}
                                 : place(middle, radius * (speaker.high ? 0.72f : 1.0f), speaker.angle);
            const Rect box{at.x - 13.0f, at.y - 9.0f, 26.0f, 18.0f};
            const float level = std::clamp(1.0f + gainToDb(context.telemetry.meter(s)) / 48.0f, 0.0f, 1.0f);
            canvas.fillRect(box, theme::background);
            canvas.fillRect({box.x, box.bottom() - level * box.h, box.w, level * box.h}, theme::accent.withAlpha(0.4f));
            canvas.strokeRect(box, theme::track, 1.0f);
            canvas.text(at.x, at.y, speaker.name, 10.0f, theme::text, Align::Center);
        }

        const ParamStore& p = context.params;
        const double angle =
            p.get(kSpin) == 0.0 ? p.get(kDirection) : static_cast<double>(context.telemetry.meter(kAngleMeter));
        const float distance = p.getf(kDistance) * 0.01f * radius * 0.86f;
        for (const double side : {-0.5, 0.5}) {
            const Point at = place(middle, distance, angle + side * p.get(kWidth));
            canvas.circle(at, 9.0f, theme::accent);
            canvas.text(at.x, at.y, side < 0.0 ? "L" : "R", 10.0f, theme::panel, Align::Center, true);
        }
        canvas.text(area.x + 10.0f, area.y + 12.0f, layouts()[layout].name, 12.0f, theme::text, Align::Left, true);
        canvas.text(area.x + 10.0f, area.y + 28.0f, "Set by the track", 10.0f, theme::muted);
    }

    void pointerDown(const Pointer& pointer, Rect area, GraphContext& context) override {
        for (const Id id : {kDirection, kDistance}) context.edits.beginEdit(id);
        if (pointer.reset) {
            context.edits.changeParam(kDirection, 0.0);
            context.edits.changeParam(kDistance, 100.0);
        } else {
            pointerDrag(pointer, area, context);
        }
    }
    void pointerDrag(const Pointer& pointer, Rect area, GraphContext& context) override {
        const float x = pointer.position.x - area.centerX(), y = pointer.position.y - area.centerY();
        const float away = std::hypot(x, y);
        context.edits.changeParam(kDistance,
                                  std::min(100.0, static_cast<double>(away / (reach(area) * 0.86f)) * 100.0));
        // Close to the middle, the direction would jump around.
        if (away > 6.0f) context.edits.changeParam(kDirection, static_cast<double>(std::atan2(x, -y)) * 180.0 / kPi);
    }
    void pointerUp(GraphContext& context) override {
        for (const Id id : {kDirection, kDistance}) context.edits.endEdit(id);
    }

    bool tick(GraphContext& context) override {
        float sum = context.telemetry.meter(kAngleMeter);
        for (size_t s = 0; s < kMaxSpeakers; ++s) sum += context.telemetry.meter(s);
        sum += static_cast<float>(context.telemetry.outputLayout()) * 1000.0f;
        const bool moving = sum != last_;
        last_ = sum;
        return moving;
    }

private:
    static float reach(Rect area) { return 0.5f * area.h - 18.0f; }
    static Point place(Point middle, float radius, double degrees) {
        const double a = degrees * kPi / 180.0;
        return {middle.x + radius * static_cast<float>(std::sin(a)),
                middle.y - radius * static_cast<float>(std::cos(a))};
    }
    float last_ = -1.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.surround";
        p.name = "Beleth Surround";
        p.description = "Surround panner for stereo sounds, up to 7.1.4";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_SURROUND};
        p.outputLayouts = layouts();
        p.usualLayout = 2;
        p.params = {
            linear(kDirection, "direction", "Direction", -180.0, 180.0, 0.0, Unit::Degrees),
            linear(kWidth, "width", "Width", 0.0, 180.0, 60.0, Unit::Degrees),
            percent(kDistance, "distance", "Distance", 0.0, 100.0, 100.0),
            percent(kHeight, "height", "Height", 0.0, 100.0, 0.0),
            linear(kSpin, "spin", "Turns by itself", -2.0, 2.0, 0.0, Unit::Hertz),
            percent(kCentre, "centre", "Use the centre", 0.0, 100.0, 100.0),
            level(kLfe, "lfe", "Send to LFE", -60.0, 6.0, -60.0),
            level(kVolume, "volume", "Volume", -60.0, 12.0, 0.0),
        };
        p.presets = {
            {"Voice in the centre",
             "Narrow and in front: dialogue belongs to the picture",
             {{"width", 0}, {"direction", 0}}},
            {"Music around the front",
             "Wide, off the centre, a little into the room",
             {{"width", 90}, {"distance", 80}, {"centre", 0}}},
            {"Behind the listener", "For crowds, echoes and surprises", {{"direction", 180}, {"width", 80}}},
            {"Everywhere", "All speakers alike, for rain, rooms and drones", {{"distance", 0}, {"width", 180}}},
            {"Above", "From the height speakers of a 7.1.4 room", {{"height", 100}, {"width", 90}}},
            {"Slow circle", "Once around the room in ten seconds", {{"spin", 0.1}, {"width", 20}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<SurroundProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<RoomGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::surround
