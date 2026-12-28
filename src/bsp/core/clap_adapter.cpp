// SPDX-License-Identifier: MIT
// The only file that talks to the host. VST3 and Audio Unit builds go through it too, by way of clap-wrapper.
#include "bsp/core/clap_adapter.hpp"

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

#include "bsp/dsp/denormals.hpp"
#include "bsp/gui/editor.hpp"
#include "bsp/gui/window.hpp"

namespace bsp {

namespace {

const PluginInfo* gInfo = nullptr;
clap_plugin_descriptor_t gDescriptor;
std::vector<const char*> gFeatures;

#if defined(__APPLE__)
constexpr const char* kWindowApi = CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
constexpr const char* kWindowApi = CLAP_WINDOW_API_WIN32;
#else
constexpr const char* kWindowApi = CLAP_WINDOW_API_X11;
#endif

void copyText(char* destination, size_t capacity, const std::string& text) {
    if (capacity == 0) return;
    const size_t length = std::min(capacity - 1, text.size());
    std::memcpy(destination, text.data(), length);
    destination[length] = '\0';
}

// Presets are known to hosts by position, written so that sorting the text keeps the order.
std::string factoryPresetKey(size_t index) {
    char key[16];
    std::snprintf(key, sizeof(key), "%03u", static_cast<unsigned>(index));
    return key;
}
int factoryPresetIndex(const char* key) {
    for (size_t i = 0; key != nullptr && i <= gInfo->presets.size(); ++i)
        if (factoryPresetKey(i) == key) return static_cast<int>(i);
    return -1;
}

struct UiEvent {
    enum Kind : uint8_t { Begin, Value, End } kind;
    uint32_t id;
    double value;
};

// One writer (UI), one reader (whichever thread the host uses to collect events).
class UiEventQueue {
public:
    bool push(const UiEvent& event) {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) >= events_.size()) return false;
        events_[head % events_.size()] = event;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }
    bool peek(UiEvent& event) const {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        event = events_[tail % events_.size()];
        return true;
    }
    void pop() { tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

private:
    std::array<UiEvent, 1024> events_{};
    std::atomic<uint32_t> head_{0}, tail_{0};
};

class Instance final : public EditSink {
public:
    explicit Instance(const clap_host_t* host)
        : host_(host), info_(*gInfo), params_(info_.params), presets_(info_, params_, userPresetFolder(info_)) {
        plugin_.desc = &gDescriptor;
        plugin_.plugin_data = this;
        plugin_.init = [](const clap_plugin_t* p) { return self(p).init(); };
        plugin_.destroy = [](const clap_plugin_t* p) { delete &self(p); };
        plugin_.activate = [](const clap_plugin_t* p, double rate, uint32_t, uint32_t max) {
            return self(p).activate(rate, max);
        };
        plugin_.deactivate = [](const clap_plugin_t* p) { self(p).active_ = false; };
        plugin_.start_processing = [](const clap_plugin_t*) { return true; };
        plugin_.stop_processing = [](const clap_plugin_t*) {};
        plugin_.reset = [](const clap_plugin_t* p) { self(p).processor_->reset(); };
        plugin_.process = [](const clap_plugin_t* p, const clap_process_t* process) {
            return self(p).process(*process);
        };
        plugin_.get_extension = [](const clap_plugin_t* p, const char* id) { return self(p).extension(id); };
        plugin_.on_main_thread = [](const clap_plugin_t* p) { self(p).onMainThread(); };
    }

    ~Instance() override { destroyGui(); }

    const clap_plugin_t* clap() const { return &plugin_; }

    // EditSink: called by the window, on the main thread.
    void beginEdit(uint32_t id) override { sendToHost({UiEvent::Begin, id, 0.0}); }
    void endEdit(uint32_t id) override { sendToHost({UiEvent::End, id, 0.0}); }
    void changeParam(uint32_t id, double value) override {
        const int index = params_.indexOf(id);
        if (index < 0) return;
        params_.set(id, value);
        sendToHost({UiEvent::Value, id, toHost(params_.info(static_cast<size_t>(index)), params_.get(id))});
        serviceProcessor();
    }
    void fileChosen(const std::string& path) override {
        params_.setText(info_.fileKey, path);
        if (hostState_ != nullptr) hostState_->mark_dirty(host_);
        serviceProcessor();
    }
    void presetChanged() override {
        if (hostParams_ != nullptr) hostParams_->rescan(host_, CLAP_PARAM_RESCAN_VALUES);
        if (hostState_ != nullptr) hostState_->mark_dirty(host_);
        serviceProcessor();
    }

private:
    static Instance& self(const clap_plugin_t* plugin) { return *static_cast<Instance*>(plugin->plugin_data); }

    // Continuous parameters are exposed as 0..1, because VST3 and AU hosts draw automation linearly and a linear
    // frequency lane would be useless. Text conversion still shows real units.
    static double toHost(const ParamInfo& p, double value) { return p.isStepped() ? value : p.toNormalized(value); }
    static double fromHost(const ParamInfo& p, double value) {
        return p.isStepped() ? p.clamp(value) : p.fromNormalized(value);
    }

    template <typename Extension>
    const Extension* hostExtension(const char* id) const {
        return static_cast<const Extension*>(host_->get_extension(host_, id));
    }

    bool init() {
        hostParams_ = hostExtension<clap_host_params_t>(CLAP_EXT_PARAMS);
        hostState_ = hostExtension<clap_host_state_t>(CLAP_EXT_STATE);
        hostLatency_ = hostExtension<clap_host_latency_t>(CLAP_EXT_LATENCY);
        hostTimer_ = hostExtension<clap_host_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
        hostPresets_ = hostExtension<clap_host_preset_load_t>(CLAP_EXT_PRESET_LOAD);
        telemetry_.setOutputLayout(info_.usualLayout);
        processor_ = info_.createProcessor(params_, telemetry_);
        if (processor_ != nullptr) processor_->setMidiOut(&midiOut_);
        return processor_ != nullptr;
    }

    bool activate(double sampleRate, uint32_t maxFrames) {
        sampleRate_ = sampleRate;
        telemetry_.setSampleRate(sampleRate);
        silence_.assign(maxFrames, 0.0f);
        unheard_.assign(maxFrames, 0.0f);
        const uint32_t latency = processor_->latency(sampleRate);
        const bool latencyMoved = latency != latency_;
        latency_ = latency;
        processor_->prepare(sampleRate, maxFrames);
        processor_->reset();
        if (processor_->wantsMainThread()) processor_->runOnMainThread();
        restartRequested_ = false;
        active_ = true;
        if (latencyMoved && hostLatency_ != nullptr) hostLatency_->changed(host_);
        return true;
    }

    void sendToHost(const UiEvent& event) {
        uiEvents_.push(event);
        if (hostParams_ != nullptr) hostParams_->request_flush(host_);
    }

    void onMainThread() {
        if (!processor_->wantsMainThread()) return;
        const uint32_t before = params_.textRevision();
        processor_->runOnMainThread();
        if (params_.textRevision() != before && hostState_ != nullptr) hostState_->mark_dirty(host_);
    }

    void serviceProcessor() {
        checkLatency();
        onMainThread();
    }

    void checkLatency() {
        if (active_ && processor_->latency(sampleRate_) != latency_ && !restartRequested_.exchange(true))
            host_->request_restart(host_);
    }

    // How long the plugin still sounds after its input has gone silent: the delay it adds, the ringing of ordinary
    // filters, and whatever the processor knows about.
    uint32_t tail() const {
        const uint64_t all = uint64_t{processor_->tail()} + latency_ + static_cast<uint64_t>(0.1 * sampleRate_);
        return all >= Processor::kEndless ? std::numeric_limits<uint32_t>::max() : static_cast<uint32_t>(all);
    }

    void collectUiEvents(const clap_output_events_t* out) {
        UiEvent event;
        while (uiEvents_.peek(event)) {
            bool sent = false;
            if (event.kind == UiEvent::Value) {
                clap_event_param_value_t value = {};
                value.header = {sizeof(value), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
                value.param_id = event.id;
                value.note_id = value.port_index = value.channel = value.key = -1;
                value.value = event.value;
                sent = out->try_push(out, &value.header);
            } else {
                clap_event_param_gesture_t gesture = {};
                const auto type = static_cast<uint16_t>(event.kind == UiEvent::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                                     : CLAP_EVENT_PARAM_GESTURE_END);
                gesture.header = {sizeof(gesture), 0, CLAP_CORE_EVENT_SPACE_ID, type, 0};
                gesture.param_id = event.id;
                sent = out->try_push(out, &gesture.header);
            }
            if (!sent) return;  // The host is full: keep the rest for next time.
            uiEvents_.pop();
        }
    }

    void handleEvent(const clap_event_header_t& header) {
        if (header.space_id != CLAP_CORE_EVENT_SPACE_ID) return;
        switch (header.type) {
            case CLAP_EVENT_PARAM_VALUE: {
                const auto& event = reinterpret_cast<const clap_event_param_value_t&>(header);
                const int index = params_.indexOf(event.param_id);
                if (index < 0) return;
                params_.set(event.param_id, fromHost(params_.info(static_cast<size_t>(index)), event.value));
                checkLatency();
                break;
            }
            case CLAP_EVENT_NOTE_ON:
            case CLAP_EVENT_NOTE_OFF:
            case CLAP_EVENT_NOTE_CHOKE: {
                const auto& event = reinterpret_cast<const clap_event_note_t&>(header);
                const int channel = std::max<int>(0, event.channel);
                if (event.key < 0)  // Means "every key".
                    processor_->midi(MidiMessage::controller(channel, 123, 0));
                else if (header.type != CLAP_EVENT_NOTE_ON)
                    processor_->midi(MidiMessage::noteOff(channel, event.key));
                else
                    processor_->midi(MidiMessage::noteOn(
                        channel, event.key, std::clamp(static_cast<int>(std::lround(event.velocity * 127.0)), 1, 127)));
                break;
            }
            case CLAP_EVENT_MIDI: {
                const auto& data = reinterpret_cast<const clap_event_midi_t&>(header).data;
                processor_->midi({data[0], data[1], data[2]});
                break;
            }
            default: break;
        }
    }

    const float* inputChannel(const clap_process_t& process, uint32_t port, uint32_t channel) const {
        if (port >= process.audio_inputs_count) return nullptr;
        const clap_audio_buffer_t& buffer = process.audio_inputs[port];
        if (buffer.data32 == nullptr || buffer.channel_count == 0) return nullptr;
        return buffer.data32[std::min(channel, buffer.channel_count - 1)];
    }

    // ---- Output layouts ----

    const SpeakerLayout* layout(size_t index) const {
        return index < info_.outputLayouts.size() ? &info_.outputLayouts[index] : nullptr;
    }
    static const char* portType(size_t channels) { return channels == 2 ? CLAP_PORT_STEREO : CLAP_PORT_SURROUND; }
    uint32_t outputChannels() const {
        const SpeakerLayout* now = layout(telemetry_.outputLayout());
        return now != nullptr ? static_cast<uint32_t>(now->speakers.size()) : 2u;
    }

    // The layout that fits what the host asks for, or -1. The input stays stereo.
    int layoutFor(const clap_audio_port_configuration_request_t* requests, uint32_t count) const {
        int found = static_cast<int>(telemetry_.outputLayout());
        for (uint32_t r = 0; r < count; ++r) {
            const clap_audio_port_configuration_request_t& request = requests[r];
            if (request.port_index != 0) return -1;
            if (request.is_input) {
                if (request.channel_count != 2) return -1;
                continue;
            }
            const bool hasMap = request.port_type != nullptr && request.port_details != nullptr &&
                                std::strcmp(request.port_type, CLAP_PORT_SURROUND) == 0;
            found = -1;
            for (size_t i = 0; i < info_.outputLayouts.size() && found < 0; ++i) {
                const std::vector<uint8_t>& speakers = info_.outputLayouts[i].speakers;
                if (speakers.size() == request.channel_count &&
                    (!hasMap ||
                     std::equal(speakers.begin(), speakers.end(), static_cast<const uint8_t*>(request.port_details))))
                    found = static_cast<int>(i);
            }
            if (found < 0) return -1;
        }
        return found;
    }

    bool useLayout(int index) {
        if (active_ || index < 0 || layout(static_cast<size_t>(index)) == nullptr) return false;
        telemetry_.setOutputLayout(static_cast<size_t>(index));
        return true;
    }

    clap_process_status process(const clap_process_t& process) {
        const ScopedFlushDenormals noDenormals;
        if (process.audio_outputs_count == 0 || process.audio_outputs[0].channel_count < 2 ||
            process.audio_outputs[0].data32 == nullptr || process.frames_count > silence_.size())
            return CLAP_PROCESS_ERROR;

        AudioBlock whole;
        const uint32_t mainPort = 0, sidePort = info_.instrument ? 0 : 1;
        for (uint32_t c = 0; c < 2; ++c) {
            whole.in[c] = info_.instrument ? nullptr : inputChannel(process, mainPort, c);
            if (whole.in[c] == nullptr) whole.in[c] = silence_.data();
            whole.side[c] = info_.sidechain ? inputChannel(process, sidePort, c) : nullptr;
            whole.out[c] = process.audio_outputs[0].data32[c];
        }
        const uint32_t outputs = outputChannels(), given = std::min(outputs, process.audio_outputs[0].channel_count);
        for (uint32_t c = 2; c < outputs; ++c)
            whole.out[c] = c < given ? process.audio_outputs[0].data32[c] : unheard_.data();
        if (process.transport != nullptr && (process.transport->flags & CLAP_TRANSPORT_HAS_TEMPO) != 0 &&
            process.transport->tempo > 0.0)
            tempo_ = process.transport->tempo;
        whole.tempo = tempo_;
        if (process.transport != nullptr && (process.transport->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0) {
            whole.playing = (process.transport->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
            whole.beat = static_cast<double>(process.transport->song_pos_beats) / CLAP_BEATTIME_FACTOR;
        }
        midiOut_.clear();

        // Split the block at every event, which makes automation and notes sample accurate.
        const uint32_t eventCount = process.in_events->size(process.in_events);
        uint32_t nextEvent = 0, position = 0;
        while (position < process.frames_count) {
            uint32_t end = process.frames_count;
            midiOut_.setOrigin(position);
            for (; nextEvent < eventCount; ++nextEvent) {
                const clap_event_header_t* event = process.in_events->get(process.in_events, nextEvent);
                if (event->time > position) {
                    end = std::min(end, event->time);
                    break;
                }
                handleEvent(*event);
            }
            AudioBlock part = whole;
            part.frames = end - position;
            part.beat += position * tempo_ / 60.0 / sampleRate_;
            for (int c = 0; c < 2; ++c) {
                part.in[c] += position;
                if (part.side[c] != nullptr) part.side[c] += position;
            }
            for (uint32_t c = 0; c < outputs; ++c) part.out[c] += position;
            processor_->process(part);
            position = end;
        }
        for (; nextEvent < eventCount; ++nextEvent) handleEvent(*process.in_events->get(process.in_events, nextEvent));

        collectUiEvents(process.out_events);
        sendMidi(*process.out_events, process.frames_count);
        if (processor_->wantsMainThread()) host_->request_callback(host_);
        return info_.receivesNotes() || info_.sendsNotes() ? CLAP_PROCESS_CONTINUE : CLAP_PROCESS_TAIL;
    }

    void sendMidi(const clap_output_events_t& out, uint32_t frames) const {
        for (const MidiOut::Event& e : midiOut_) {
            clap_event_midi_t event = {};
            event.header = {sizeof(event), std::min(e.frame, frames - 1), CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
            event.data[0] = e.message.status;
            event.data[1] = e.message.data1;
            event.data[2] = e.message.data2;
            out.try_push(&out, &event.header);
        }
    }

    // The host's own preset browser. User presets stay out of it: hosts already have a way to save those.
    bool loadFactoryPreset(uint32_t kind, const char* location, const char* loadKey) {
        const int index = kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN ? factoryPresetIndex(loadKey) : -1;
        if (index < 0 || !presets_.load(static_cast<size_t>(index))) {
            if (hostPresets_ != nullptr)
                hostPresets_->on_error(host_, kind, location, loadKey, 0, "There is no such preset");
            return false;
        }
        presetChanged();
        if (hostPresets_ != nullptr) hostPresets_->loaded(host_, kind, location, loadKey);
        return true;
    }

    // ---- GUI -------------------------------------------------------------------------------------------------------

    bool createGui() {
        destroyGui();
        editor_ = std::make_unique<Editor>(info_, params_, telemetry_, presets_, *this);
        window_ = Window::create(*editor_, editor_->width(), editor_->height());
        editor_->attach(window_.get());
        guiWidth_ = static_cast<uint32_t>(std::lround(editor_->width() * guiScale_));
        guiHeight_ = static_cast<uint32_t>(std::lround(editor_->height() * guiScale_));
        window_->setSize(static_cast<int>(guiWidth_), static_cast<int>(guiHeight_));
#if !defined(__APPLE__) && !defined(_WIN32)
        if (hostTimer_ != nullptr) hostTimer_->register_timer(host_, 16, &timer_);
#endif
        return true;
    }

    void destroyGui() {
        if (timer_ != CLAP_INVALID_ID && hostTimer_ != nullptr) hostTimer_->unregister_timer(host_, timer_);
        timer_ = CLAP_INVALID_ID;
        if (editor_ != nullptr) editor_->pointerUp();
        window_.reset();
        editor_.reset();
    }

    // The window keeps its proportions: everything inside simply scales.
    void fitGui(uint32_t& width, uint32_t& height) const {
        const double w = editor_->width(), h = editor_->height();
        const double scale = std::clamp(std::min(width / w, height / h), 0.6, 4.0);
        width = static_cast<uint32_t>(std::lround(w * scale));
        height = static_cast<uint32_t>(std::lround(h * scale));
    }

    const void* extension(const char* id) const;

    static const clap_plugin_params_t kParams;
    static const clap_plugin_state_t kState;
    static const clap_plugin_audio_ports_t kAudioPorts;
    static const clap_plugin_configurable_audio_ports_t kConfigurablePorts;
    static const clap_plugin_audio_ports_config_t kPortsConfig;
    static const clap_plugin_audio_ports_config_info_t kPortsConfigInfo;
    static const clap_plugin_surround_t kSurround;
    static const clap_plugin_note_ports_t kNotePorts;
    static const clap_plugin_latency_t kLatency;
    static const clap_plugin_tail_t kTail;
    static const clap_plugin_gui_t kGui;
    static const clap_plugin_timer_support_t kTimer;
    static const clap_plugin_preset_load_t kPresetLoad;

    clap_plugin_t plugin_ = {};
    const clap_host_t* host_;
    const PluginInfo& info_;
    ParamStore params_;
    PresetBank presets_;
    Telemetry telemetry_;
    std::unique_ptr<Processor> processor_;
    MidiOut midiOut_;

    const clap_host_params_t* hostParams_ = nullptr;
    const clap_host_state_t* hostState_ = nullptr;
    const clap_host_latency_t* hostLatency_ = nullptr;
    const clap_host_timer_support_t* hostTimer_ = nullptr;
    const clap_host_preset_load_t* hostPresets_ = nullptr;

    std::vector<float> silence_;
    std::vector<float> unheard_;  // For outputs that the host does not take.
    double sampleRate_ = 48000.0;
    double tempo_ = 120.0;
    uint32_t latency_ = 0;
    std::atomic<bool> active_{false};
    std::atomic<bool> restartRequested_{false};
    UiEventQueue uiEvents_;

    std::unique_ptr<Editor> editor_;
    std::unique_ptr<Window> window_;
    double guiScale_ = 1.0;
    uint32_t guiWidth_ = 0, guiHeight_ = 0;
    clap_id timer_ = CLAP_INVALID_ID;
};

const clap_plugin_params_t Instance::kParams = {
    [](const clap_plugin_t* p) { return static_cast<uint32_t>(self(p).params_.size()); },
    [](const clap_plugin_t* plugin, uint32_t index, clap_param_info_t* out) {
        const Instance& i = self(plugin);
        if (index >= i.params_.size()) return false;
        const ParamInfo& p = i.params_.info(index);
        std::memset(out, 0, sizeof(*out));
        out->id = p.id;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;
        if (p.isStepped()) out->flags |= CLAP_PARAM_IS_STEPPED;
        if (!p.choices.empty()) out->flags |= CLAP_PARAM_IS_ENUM;
        // Hosts list parameters without our tabs, so the tab becomes part of the name.
        copyText(out->name, sizeof(out->name), p.page.empty() ? p.name : p.page + " " + p.name);
        copyText(out->module, sizeof(out->module), p.page);
        out->min_value = p.isStepped() ? p.min : 0.0;
        out->max_value = p.isStepped() ? p.max : 1.0;
        out->default_value = toHost(p, p.def);
        return true;
    },
    [](const clap_plugin_t* plugin, clap_id id, double* value) {
        const Instance& i = self(plugin);
        const int index = i.params_.indexOf(id);
        if (index < 0) return false;
        *value = toHost(i.params_.info(static_cast<size_t>(index)), i.params_.get(id));
        return true;
    },
    [](const clap_plugin_t* plugin, clap_id id, double value, char* out, uint32_t capacity) {
        const Instance& i = self(plugin);
        const int index = i.params_.indexOf(id);
        if (index < 0) return false;
        const ParamInfo& p = i.params_.info(static_cast<size_t>(index));
        copyText(out, capacity, p.format(fromHost(p, value)));
        return true;
    },
    [](const clap_plugin_t* plugin, clap_id id, const char* text, double* value) {
        const Instance& i = self(plugin);
        const int index = i.params_.indexOf(id);
        if (index < 0) return false;
        const ParamInfo& p = i.params_.info(static_cast<size_t>(index));
        double plain = 0.0;
        if (!p.parse(text, plain)) return false;
        *value = toHost(p, plain);
        return true;
    },
    [](const clap_plugin_t* plugin, const clap_input_events_t* in, const clap_output_events_t* out) {
        Instance& i = self(plugin);
        for (uint32_t n = 0; n < in->size(in); ++n) i.handleEvent(*in->get(in, n));
        i.collectUiEvents(out);
        if (i.processor_->wantsMainThread()) i.host_->request_callback(i.host_);
    }};

const clap_plugin_state_t Instance::kState = {[](const clap_plugin_t* plugin, const clap_ostream_t* stream) {
                                                  const std::string data = self(plugin).params_.serialize();
                                                  for (size_t sent = 0; sent < data.size();) {
                                                      const int64_t n =
                                                          stream->write(stream, data.data() + sent, data.size() - sent);
                                                      if (n <= 0) return false;
                                                      sent += static_cast<size_t>(n);
                                                  }
                                                  return true;
                                              },
                                              [](const clap_plugin_t* plugin, const clap_istream_t* stream) {
                                                  Instance& i = self(plugin);
                                                  std::string data;
                                                  char buffer[4096];
                                                  for (;;) {
                                                      const int64_t n = stream->read(stream, buffer, sizeof(buffer));
                                                      if (n < 0) return false;
                                                      if (n == 0) break;
                                                      data.append(buffer, static_cast<size_t>(n));
                                                  }
                                                  if (!i.params_.deserialize(data)) return false;
                                                  if (i.hostParams_ != nullptr)
                                                      i.hostParams_->rescan(i.host_, CLAP_PARAM_RESCAN_VALUES);
                                                  i.serviceProcessor();
                                                  return true;
                                              }};

const clap_plugin_audio_ports_t Instance::kAudioPorts = {
    [](const clap_plugin_t* plugin, bool isInput) {
        const PluginInfo& info = self(plugin).info_;
        if (!isInput) return 1u;
        return (info.instrument ? 0u : 1u) + (info.sidechain ? 1u : 0u);
    },
    [](const clap_plugin_t* plugin, uint32_t index, bool isInput, clap_audio_port_info_t* out) {
        const PluginInfo& info = self(plugin).info_;
        if (index >= kAudioPorts.count(plugin, isInput)) return false;
        const bool isMain = index == 0;
        std::memset(out, 0, sizeof(*out));
        out->id = index;
        copyText(out->name, sizeof(out->name), !isMain ? "Sidechain" : isInput ? "Input" : "Output");
        out->flags = isMain ? static_cast<uint32_t>(CLAP_AUDIO_PORT_IS_MAIN) : 0u;
        out->channel_count = isInput ? 2 : self(plugin).outputChannels();
        out->port_type = portType(out->channel_count);
        const bool sameShape = !info.instrument && info.outputLayouts.empty();
        out->in_place_pair = isMain && sameShape ? 0 : CLAP_INVALID_ID;
        return true;
    }};

const clap_plugin_configurable_audio_ports_t Instance::kConfigurablePorts = {
    [](const clap_plugin_t* p, const clap_audio_port_configuration_request_t* requests, uint32_t count) {
        return self(p).layoutFor(requests, count) >= 0;
    },
    [](const clap_plugin_t* p, const clap_audio_port_configuration_request_t* requests, uint32_t count) {
        return self(p).useLayout(self(p).layoutFor(requests, count));
    }};

// The same choice for hosts that prefer to pick from a list.
const clap_plugin_audio_ports_config_t Instance::kPortsConfig = {
    [](const clap_plugin_t* p) { return static_cast<uint32_t>(self(p).info_.outputLayouts.size()); },
    [](const clap_plugin_t* p, uint32_t index, clap_audio_ports_config_t* out) {
        const SpeakerLayout* layout = self(p).layout(index);
        if (layout == nullptr) return false;
        std::memset(out, 0, sizeof(*out));
        out->id = index;
        copyText(out->name, sizeof(out->name), layout->name);
        out->input_port_count = out->output_port_count = 1;
        out->has_main_input = out->has_main_output = true;
        out->main_input_channel_count = 2;
        out->main_input_port_type = CLAP_PORT_STEREO;
        out->main_output_channel_count = static_cast<uint32_t>(layout->speakers.size());
        out->main_output_port_type = portType(layout->speakers.size());
        return true;
    },
    [](const clap_plugin_t* p, clap_id id) { return self(p).useLayout(static_cast<int>(std::min(id, 0xFFFFu))); }};

const clap_plugin_audio_ports_config_info_t Instance::kPortsConfigInfo = {
    [](const clap_plugin_t* p) { return static_cast<clap_id>(self(p).telemetry_.outputLayout()); },
    [](const clap_plugin_t* p, clap_id config, uint32_t port, bool isInput, clap_audio_port_info_t* out) {
        const SpeakerLayout* layout = self(p).layout(config);
        if (layout == nullptr || !kAudioPorts.get(p, port, isInput, out)) return false;
        if (!isInput) {
            out->channel_count = static_cast<uint32_t>(layout->speakers.size());
            out->port_type = portType(out->channel_count);
        }
        return true;
    }};

const clap_plugin_surround_t Instance::kSurround = {
    [](const clap_plugin_t* p, uint64_t mask) {
        for (const SpeakerLayout& layout : self(p).info_.outputLayouts) {
            uint64_t own = 0;
            for (const uint8_t speaker : layout.speakers) own |= uint64_t{1} << speaker;
            if (own == mask) return true;
        }
        return false;
    },
    [](const clap_plugin_t* p, bool isInput, uint32_t port, uint8_t* map, uint32_t capacity) {
        const SpeakerLayout* layout = self(p).layout(self(p).telemetry_.outputLayout());
        if (isInput || port != 0 || layout == nullptr || capacity < layout->speakers.size()) return 0u;
        std::copy(layout->speakers.begin(), layout->speakers.end(), map);
        return static_cast<uint32_t>(layout->speakers.size());
    }};

const clap_plugin_note_ports_t Instance::kNotePorts = {
    [](const clap_plugin_t* p, bool isInput) {
        const PluginInfo& info = self(p).info_;
        return (isInput ? info.receivesNotes() : info.sendsNotes()) ? 1u : 0u;
    },
    [](const clap_plugin_t* plugin, uint32_t index, bool isInput, clap_note_port_info_t* out) {
        if (index >= kNotePorts.count(plugin, isInput)) return false;
        std::memset(out, 0, sizeof(*out));
        out->id = 0;  // clap-wrapper takes ids for indices when it sends MIDI from an Audio Unit.
        out->supported_dialects = CLAP_NOTE_DIALECT_MIDI;
        if (isInput) out->supported_dialects |= CLAP_NOTE_DIALECT_CLAP;
        out->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;  // Carries pitch bend.
        copyText(out->name, sizeof(out->name), isInput ? "MIDI in" : "MIDI out");
        return true;
    }};

const clap_plugin_latency_t Instance::kLatency = {[](const clap_plugin_t* p) { return self(p).latency_; }};
const clap_plugin_tail_t Instance::kTail = {[](const clap_plugin_t* p) { return self(p).tail(); }};

const clap_plugin_gui_t Instance::kGui = {
    [](const clap_plugin_t*, const char* api, bool floating) { return !floating && std::strcmp(api, kWindowApi) == 0; },
    [](const clap_plugin_t*, const char** api, bool* floating) {
        *api = kWindowApi;
        *floating = false;
        return true;
    },
    [](const clap_plugin_t* p, const char* api, bool floating) {
        return !floating && std::strcmp(api, kWindowApi) == 0 && self(p).createGui();
    },
    [](const clap_plugin_t* p) { self(p).destroyGui(); },
    [](const clap_plugin_t* p, double scale) {
#if defined(__APPLE__)
        (void)p;
        (void)scale;
        return false;  // macOS works in points; the window reads the real scale itself.
#else
        Instance& i = self(p);
        if (scale <= 0.0) return false;
        i.guiScale_ = scale;
        if (i.window_ != nullptr) {
            i.guiWidth_ = static_cast<uint32_t>(std::lround(i.editor_->width() * scale));
            i.guiHeight_ = static_cast<uint32_t>(std::lround(i.editor_->height() * scale));
            i.window_->setSize(static_cast<int>(i.guiWidth_), static_cast<int>(i.guiHeight_));
        }
        return true;
#endif
    },
    [](const clap_plugin_t* p, uint32_t* width, uint32_t* height) {
        if (self(p).window_ == nullptr) return false;
        *width = self(p).guiWidth_;
        *height = self(p).guiHeight_;
        return true;
    },
    [](const clap_plugin_t*) { return true; },
    [](const clap_plugin_t* p, clap_gui_resize_hints_t* hints) {
        if (self(p).editor_ == nullptr) return false;
        *hints = {true, true, true, static_cast<uint32_t>(self(p).editor_->width()),
                  static_cast<uint32_t>(self(p).editor_->height())};
        return true;
    },
    [](const clap_plugin_t* p, uint32_t* width, uint32_t* height) {
        if (self(p).editor_ == nullptr) return false;
        self(p).fitGui(*width, *height);
        return true;
    },
    [](const clap_plugin_t* p, uint32_t width, uint32_t height) {
        Instance& i = self(p);
        if (i.window_ == nullptr) return false;
        i.fitGui(width, height);
        i.guiWidth_ = width;
        i.guiHeight_ = height;
        i.window_->setSize(static_cast<int>(width), static_cast<int>(height));
        return true;
    },
    [](const clap_plugin_t* p, const clap_window_t* window) {
        if (self(p).window_ == nullptr) return false;
#if defined(__APPLE__)
        return self(p).window_->setParent(window->cocoa);
#elif defined(_WIN32)
        return self(p).window_->setParent(window->win32);
#else
        return self(p).window_->setParent(reinterpret_cast<void*>(static_cast<uintptr_t>(window->x11)));
#endif
    },
    [](const clap_plugin_t*, const clap_window_t*) { return false; },
    [](const clap_plugin_t*, const char*) {},
    [](const clap_plugin_t* p) {
        if (self(p).window_ == nullptr) return false;
        self(p).window_->setVisible(true);
        return true;
    },
    [](const clap_plugin_t* p) {
        if (self(p).window_ == nullptr) return false;
        self(p).window_->setVisible(false);
        return true;
    }};

const clap_plugin_timer_support_t Instance::kTimer = {[](const clap_plugin_t* p, clap_id) {
    if (self(p).window_ != nullptr) self(p).window_->pump();
}};

const clap_plugin_preset_load_t Instance::kPresetLoad = {
    [](const clap_plugin_t* p, uint32_t kind, const char* location, const char* loadKey) {
        return self(p).loadFactoryPreset(kind, location, loadKey);
    }};

const void* Instance::extension(const char* id) const {
    const auto is = [id](const char* other) { return std::strcmp(id, other) == 0; };
    if (is(CLAP_EXT_PARAMS)) return &kParams;
    if (is(CLAP_EXT_STATE)) return &kState;
    if (is(CLAP_EXT_AUDIO_PORTS)) return &kAudioPorts;
    if (!info_.outputLayouts.empty()) {
        if (is(CLAP_EXT_CONFIGURABLE_AUDIO_PORTS) || is(CLAP_EXT_CONFIGURABLE_AUDIO_PORTS_COMPAT))
            return &kConfigurablePorts;
        if (is(CLAP_EXT_AUDIO_PORTS_CONFIG)) return &kPortsConfig;
        if (is(CLAP_EXT_AUDIO_PORTS_CONFIG_INFO) || is(CLAP_EXT_AUDIO_PORTS_CONFIG_INFO_COMPAT))
            return &kPortsConfigInfo;
        if (is(CLAP_EXT_SURROUND) || is(CLAP_EXT_SURROUND_COMPAT)) return &kSurround;
    }
    if (is(CLAP_EXT_NOTE_PORTS)) return info_.receivesNotes() || info_.sendsNotes() ? &kNotePorts : nullptr;
    if (is(CLAP_EXT_LATENCY)) return &kLatency;
    if (is(CLAP_EXT_TAIL)) return &kTail;
    if (is(CLAP_EXT_GUI)) return &kGui;
    if (is(CLAP_EXT_TIMER_SUPPORT)) return &kTimer;
    if (is(CLAP_EXT_PRESET_LOAD) || is(CLAP_EXT_PRESET_LOAD_COMPAT)) return &kPresetLoad;
    return nullptr;
}

const clap_plugin_factory_t kFactory = {
    [](const clap_plugin_factory_t*) { return 1u; },
    [](const clap_plugin_factory_t*, uint32_t index) -> const clap_plugin_descriptor_t* {
        return index == 0 ? &gDescriptor : nullptr;
    },
    [](const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t* {
        if (!clap_version_is_compatible(host->clap_version) || std::strcmp(id, gDescriptor.id) != 0) return nullptr;
        return (new Instance(host))->clap();
    }};

// ---- Preset discovery ----------------------------------------------------------------------------------------------

clap_preset_discovery_provider_descriptor_t gProviderDescriptor;
std::string gProviderId;

struct PresetProvider {
    clap_preset_discovery_provider_t provider;
    const clap_preset_discovery_indexer_t* indexer;
};

bool describePresets(const clap_preset_discovery_metadata_receiver_t& to) {
    const clap_universal_plugin_id_t plugin = {"clap", gDescriptor.id};
    for (size_t i = 0; i <= gInfo->presets.size(); ++i) {
        const std::string name = i == 0 ? "Default" : gInfo->presets[i - 1].name;
        if (!to.begin_preset(&to, name.c_str(), factoryPresetKey(i).c_str())) return true;  // The host has enough.
        to.add_plugin_id(&to, &plugin);
        to.set_flags(&to, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
        to.add_creator(&to, "Beleth");
        if (i > 0) to.set_description(&to, gInfo->presets[i - 1].note.c_str());
    }
    return true;
}

const clap_preset_discovery_provider_t* createPresetProvider(const clap_preset_discovery_indexer_t* indexer) {
    auto* created = new PresetProvider{};
    created->indexer = indexer;
    created->provider.desc = &gProviderDescriptor;
    created->provider.provider_data = created;
    created->provider.init = [](const clap_preset_discovery_provider_t* p) {
        const auto* host = static_cast<PresetProvider*>(p->provider_data)->indexer;
        const clap_preset_discovery_location_t inside = {CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, "Factory presets",
                                                         CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr};
        return host->declare_location(host, &inside);
    };
    created->provider.destroy = [](const clap_preset_discovery_provider_t* p) {
        delete static_cast<PresetProvider*>(p->provider_data);
    };
    created->provider.get_metadata = [](const clap_preset_discovery_provider_t*, uint32_t kind, const char*,
                                        const clap_preset_discovery_metadata_receiver_t* receiver) {
        return kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN && describePresets(*receiver);
    };
    created->provider.get_extension = [](const clap_preset_discovery_provider_t*, const char*) -> const void* {
        return nullptr;
    };
    return &created->provider;
}

const clap_preset_discovery_factory_t kPresetFactory = {
    [](const clap_preset_discovery_factory_t*) { return 1u; },
    [](const clap_preset_discovery_factory_t*, uint32_t index) -> const clap_preset_discovery_provider_descriptor_t* {
        return index == 0 ? &gProviderDescriptor : nullptr;
    },
    [](const clap_preset_discovery_factory_t*, const clap_preset_discovery_indexer_t* indexer,
       const char* id) -> const clap_preset_discovery_provider_t* {
        return std::strcmp(id, gProviderDescriptor.id) == 0 ? createPresetProvider(indexer) : nullptr;
    }};

}  // namespace

bool entryInit(const PluginInfo& info) {
    gInfo = &info;
    gFeatures = info.features;
    gFeatures.push_back(CLAP_PLUGIN_FEATURE_STEREO);
    gFeatures.push_back(nullptr);
    gDescriptor = {CLAP_VERSION, info.id.c_str(), info.name.c_str(),        "Beleth",        BSP_URL, BSP_URL,
                   BSP_URL,      BSP_VERSION,     info.description.c_str(), gFeatures.data()};
    gProviderId = info.id + ".presets";
    gProviderDescriptor = {CLAP_VERSION, gProviderId.c_str(), info.name.c_str(), "Beleth"};
    return true;
}

void entryDeinit() {}

const void* entryGetFactory(const char* factoryId) {
    if (std::strcmp(factoryId, CLAP_PLUGIN_FACTORY_ID) == 0) return &kFactory;
    if (std::strcmp(factoryId, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0 ||
        std::strcmp(factoryId, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == 0)
        return &kPresetFactory;
    return nullptr;
}

}  // namespace bsp
