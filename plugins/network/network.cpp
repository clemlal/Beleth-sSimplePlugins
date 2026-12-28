// SPDX-License-Identifier: MIT
// Sends audio to other computers on the local network, or to another DAW on this one. Off until it is switched on.
#include <clap/plugin-features.h>

#include <cstdlib>

#include "bsp/core/handover.hpp"
#include "bsp/core/plugin.hpp"
#include "bsp/dsp/math.hpp"
#include "bsp/gui/graphs.hpp"
#include "bsp/net/audio_link.hpp"

namespace bsp::network {

namespace {

enum Id : uint32_t { kMode = 1, kChannel, kBuffer, kLevel, kKeep };
enum Mode { Off, Send, Receive };
enum Reading : size_t { kLeft, kRight, kReceivers, kWaiting, kRate, kLost };

struct Link {
    std::unique_ptr<LinkSender> sender;
    std::unique_ptr<LinkReceiver> receiver;
};

class NetworkProcessor final : public Processor {
public:
    using Processor::Processor;

    void prepare(double sampleRate, uint32_t maxFrames) override {
        if (sampleRate != sampleRate_) mode_ = -1;
        sampleRate_ = sampleRate;
        for (std::vector<float>* v : {&left_, &right_}) v->assign(maxFrames, 0.0f);
        for (Smoothed* s : {&level_, &keep_}) s->prepare(sampleRate);
        for (PeakMeter& m : meters_) m.prepare(sampleRate);
        connect();
        link_.settle();
        prepared_ = true;
    }

    void reset() override {
        update();
        level_.snap();
        keep_.snap();
        for (PeakMeter& m : meters_) m.reset();
    }

    uint32_t tail() const override { return params_.geti(kMode) == Receive ? kEndless : 0; }

    bool wantsMainThread() const override {
        return prepared_ && (params_.geti(kMode) != mode_ || params_.geti(kChannel) != channel_ || link_.canCollect());
    }
    void runOnMainThread() override {
        link_.collect();
        if (prepared_) connect();
    }

    void process(const AudioBlock& block) override {
        update();
        link_.take();
        link_.retire();
        const Link* link = link_.current();
        LinkSender* sender = link != nullptr ? link->sender.get() : nullptr;
        LinkReceiver* receiver = link != nullptr ? link->receiver.get() : nullptr;
        if (receiver != nullptr)
            receiver->pull(left_.data(), right_.data(), block.frames, sampleRate_, params_.get(kBuffer));
        for (uint32_t i = 0; i < block.frames; ++i) {
            const float inLeft = block.in[0][i], inRight = block.in[1][i];
            const float level = level_.next(), keep = keep_.next();
            left_[i] = level * (receiver != nullptr ? left_[i] : inLeft);
            right_[i] = level * (receiver != nullptr ? right_[i] : inRight);
            block.out[0][i] = keep * inLeft + (receiver != nullptr ? left_[i] : 0.0f);
            block.out[1][i] = keep * inRight + (receiver != nullptr ? right_[i] : 0.0f);
        }
        if (sender != nullptr) sender->push(left_.data(), right_.data(), block.frames);

        const bool busy = sender != nullptr || receiver != nullptr;
        telemetry_.setMeter(kLeft, busy ? meters_[0].process(left_.data(), block.frames) : 0.0f);
        telemetry_.setMeter(kRight, busy ? meters_[1].process(right_.data(), block.frames) : 0.0f);
        telemetry_.setMeter(kReceivers, sender != nullptr ? static_cast<float>(sender->receivers()) : 0.0f);
        const bool playing = receiver != nullptr && receiver->playing();
        telemetry_.setMeter(kWaiting, playing ? static_cast<float>(receiver->waitingMs()) : 0.0f);
        telemetry_.setMeter(kRate, playing ? static_cast<float>(receiver->senderRate()) : 0.0f);
        telemetry_.setMeter(kLost, playing ? static_cast<float>(receiver->lostPackets()) : 0.0f);
    }

private:
    void update() {
        level_.setTarget(params_.gain(kLevel));
        // Without a connection this is a wire.
        keep_.setTarget(params_.geti(kMode) == Off || params_.on(kKeep) ? 1.0f : 0.0f);
    }

    // Main thread.
    void connect() {
        const int mode = params_.geti(kMode), channel = params_.geti(kChannel);
        if (mode == mode_ && channel == channel_) return;
        mode_ = mode;
        channel_ = channel;
        LinkPlace place;
        place.channel = channel;
        place.onlyThisComputer = std::getenv("BELETH_NETWORK_LOCAL") != nullptr;
        auto link = std::make_unique<Link>();
        if (mode == Send) link->sender = std::make_unique<LinkSender>(place, sampleRate_);
        if (mode == Receive) link->receiver = std::make_unique<LinkReceiver>(place);
        link_.offer(std::move(link));
    }

    double sampleRate_ = 48000.0;
    std::atomic<bool> prepared_{false};
    std::atomic<int> mode_{-1}, channel_{0};
    Handover<Link> link_;
    std::vector<float> left_, right_;
    Smoothed level_, keep_;
    PeakMeter meters_[2];
};

// Says in words what is going on, above the two levels.
class NetworkGraph final : public Graph {
public:
    float height() const override { return 92.0f; }

    void paint(Canvas& canvas, Rect area, GraphContext& context) override {
        const Telemetry& t = context.telemetry;
        const int mode = context.params.geti(kMode);
        const std::string channel = std::to_string(context.params.geti(kChannel));
        const int receivers = static_cast<int>(t.meter(kReceivers));
        std::string first, second;
        bool connected = false;
        if (mode == Off) {
            first = "Off";
            second = "Choose Send here and Receive on another computer.";
        } else if (mode == Send) {
            connected = receivers > 0;
            first = !connected
                        ? "Waiting for a receiver on channel " + channel
                        : "Sending to " + std::to_string(receivers) + (receivers == 1 ? " receiver" : " receivers");
            second = "24 bit, uncompressed, only inside this network";
        } else {
            connected = t.meter(kRate) > 0.0f;
            first = connected ? "Receiving" : "Waiting for a sender on channel " + channel;
            char text[96];
            std::snprintf(text, sizeof(text), "%.1f kHz, %.0f ms waiting, %d packets lost",
                          static_cast<double>(t.meter(kRate)) * 0.001, static_cast<double>(t.meter(kWaiting)),
                          static_cast<int>(t.meter(kLost)));
            second = connected ? text : "Both have to use the same channel.";
        }
        canvas.circle({area.x + 16.0f, area.y + 18.0f}, 4.5f, connected ? theme::accent : theme::track);
        canvas.text(area.x + 28.0f, area.y + 18.0f, first, 13.0f, theme::text, Align::Left, true);
        canvas.text(area.x + 28.0f, area.y + 36.0f, second, 11.0f, theme::muted);
        for (int side = 0; side < 2; ++side) {
            const Rect bar{area.x + 28.0f, area.y + 54.0f + 14.0f * static_cast<float>(side), area.w - 44.0f, 8.0f};
            const float level = std::clamp(1.0f + gainToDb(t.meter(side == 0 ? kLeft : kRight)) / 60.0f, 0.0f, 1.0f);
            canvas.fillRect(bar, theme::background);
            canvas.fillRect({bar.x, bar.y, bar.w * level, bar.h}, theme::level);
            canvas.text(area.x + 16.0f, bar.centerY(), side == 0 ? "L" : "R", 10.0f, theme::muted, Align::Center);
        }
    }

    bool tick(GraphContext& context) override {
        float sum = static_cast<float>(context.params.geti(kMode)) * 1000.0f;
        for (size_t m = 0; m <= kLost; ++m) sum += context.telemetry.meter(m);
        return std::exchange(last_, sum) != sum;
    }

private:
    float last_ = -1.0f;
};

}  // namespace

const PluginInfo& info() {
    static const PluginInfo plugin = [] {
        PluginInfo p;
        p.id = "beleth.simpleplugins.network";
        p.name = "Beleth Network";
        p.description = "Sends audio to other computers on the local network";
        p.features = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY};
        p.params = {
            choice(kMode, "mode", "Mode", {"Off", "Send", "Receive"}, 0),
            integer(kChannel, "channel", "Channel", 1, 16, 1),
            milliseconds(kBuffer, "buffer", "Buffer", 5.0, 500.0, 60.0),
            level(kLevel, "level", "Level", -60.0, 12.0, 0.0),
            toggle(kKeep, "keep", "Keep the input", true),
        };
        p.presets = {
            {"Send this track", "Still heard here as well", {{"mode", "Send"}}},
            {"Receive by cable",
             "A wired network is steady, so little has to wait",
             {{"mode", "Receive"}, {"buffer", 15}, {"keep", 0}}},
            {"Receive by Wi-Fi",
             "Wireless packets come in bunches and need more room",
             {{"mode", "Receive"}, {"buffer", 100}, {"keep", 0}}},
        };
        p.createProcessor = [](ParamStore& s, Telemetry& t) { return std::make_unique<NetworkProcessor>(s, t); };
        p.createGraph = [] { return std::make_unique<NetworkGraph>(); };
        return p;
    }();
    return plugin;
}

}  // namespace bsp::network
