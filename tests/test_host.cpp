// SPDX-License-Identifier: MIT
// Plays the part of a CLAP host, to test the layer between the host and the processors.
#include <clap/clap.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "bsp/core/clap_adapter.hpp"
#include "check.hpp"
#include "rig.hpp"

using namespace bsp;
using namespace bsp::testing;

namespace {

union Event {
    clap_event_header_t header;
    clap_event_param_value_t value;
    clap_event_param_gesture_t gesture;
    clap_event_note_t note;
    clap_event_midi_t midi;
};

class Host {
public:
    explicit Host(const PluginInfo& info) {
        entryInit(info);
        host_.clap_version = CLAP_VERSION;
        host_.host_data = this;
        host_.name = host_.vendor = host_.url = host_.version = "test";
        host_.get_extension = [](const clap_host_t*, const char*) -> const void* { return nullptr; };
        host_.request_restart = [](const clap_host_t* h) { ++static_cast<Host*>(h->host_data)->restarts; };
        host_.request_process = [](const clap_host_t*) {};
        host_.request_callback = [](const clap_host_t* h) { ++static_cast<Host*>(h->host_data)->callbacks; };
        const auto* factory = static_cast<const clap_plugin_factory_t*>(entryGetFactory(CLAP_PLUGIN_FACTORY_ID));
        plugin = factory->create_plugin(factory, &host_, factory->get_plugin_descriptor(factory, 0)->id);
        CHECK(plugin != nullptr && plugin->init(plugin));
        params = extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
        state = extension<clap_plugin_state_t>(CLAP_EXT_STATE);
        ports = extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
    }
    ~Host() { plugin->destroy(plugin); }

    template <typename T>
    const T* extension(const char* id) const {
        return static_cast<const T*>(plugin->get_extension(plugin, id));
    }

    void addParam(uint32_t time, clap_id id, double value) {
        Event e = {};
        e.value.header = {sizeof(e.value), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        e.value.param_id = id;
        e.value.value = value;
        in.push_back(e);
    }
    void addMidi(uint32_t time, uint8_t status, uint8_t a, uint8_t b) {
        Event e = {};
        e.midi.header = {sizeof(e.midi), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
        e.midi.data[0] = status;
        e.midi.data[1] = a;
        e.midi.data[2] = b;
        in.push_back(e);
    }

    clap_process_status process(Stereo& audio) {
        float* data[2] = {audio.left.data(), audio.right.data()};
        clap_audio_buffer_t main = {}, side = {};
        main.data32 = data;
        main.channel_count = 2;
        std::vector<float> silence(audio.size());
        float* sideData[2] = {silence.data(), silence.data()};
        side.data32 = sideData;
        side.channel_count = 2;
        const clap_audio_buffer_t inputs[2] = {main, side};
        const clap_input_events_t inEvents = {
            this,
            [](const clap_input_events_t* l) { return static_cast<uint32_t>(static_cast<Host*>(l->ctx)->in.size()); },
            [](const clap_input_events_t* l, uint32_t i) -> const clap_event_header_t* {
                return &static_cast<Host*>(l->ctx)->in[i].header;
            }};
        const clap_output_events_t outEvents = {
            this, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};
        clap_process_t p = {};
        p.frames_count = static_cast<uint32_t>(audio.size());
        p.audio_inputs = inputs;
        p.audio_inputs_count = ports->count(plugin, true);
        p.audio_outputs = &main;
        p.audio_outputs_count = 1;
        p.in_events = &inEvents;
        p.out_events = &outEvents;
        const clap_process_status status = plugin->process(plugin, &p);
        in.clear();
        return status;
    }

    std::string save() const {
        std::string data;
        const clap_ostream_t stream = {
            &data, [](const clap_ostream_t* s, const void* bytes, uint64_t size) {
                const uint64_t n = std::min<uint64_t>(size, 7);  // Hosts may take small bites.
                static_cast<std::string*>(s->ctx)->append(static_cast<const char*>(bytes), n);
                return static_cast<int64_t>(n);
            }};
        CHECK(state->save(plugin, &stream));
        return data;
    }
    bool load(std::string data) const {
        const clap_istream_t stream = {&data, [](const clap_istream_t* s, void* bytes, uint64_t size) {
                                           auto& rest = *static_cast<std::string*>(s->ctx);
                                           const size_t n =
                                               std::min<size_t>({static_cast<size_t>(size), rest.size(), 5});
                                           std::memcpy(bytes, rest.data(), n);
                                           rest.erase(0, n);
                                           return static_cast<int64_t>(n);
                                       }};
        return state->load(plugin, &stream);
    }

    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    const clap_plugin_audio_ports_t* ports = nullptr;
    std::vector<Event> in;
    int restarts = 0, callbacks = 0;

private:
    clap_host_t host_ = {};
};

}  // namespace

TEST(host_runs_every_plugin) {
    for (const PluginInfo* info : allPlugins()) {
        Host host(*info);
        CHECK(host.ports->count(host.plugin, true) == (info->instrument ? 0u : 1u) + (info->sidechain ? 1u : 0u));
        CHECK(host.ports->count(host.plugin, false) == 1);
        CHECK(host.params->count(host.plugin) == info->params.size());
        CHECK(host.plugin->activate(host.plugin, 48000.0, 1, 512));
        for (int block = 0; block < 20; ++block) {
            Stereo audio = noise(512, 0.5f, static_cast<unsigned>(block));
            CHECK(host.process(audio) != CLAP_PROCESS_ERROR);
            CHECK(std::isfinite(peak(audio.left)));
        }
        host.plugin->deactivate(host.plugin);
    }
}

TEST(host_sees_valid_parameters) {
    for (const PluginInfo* info : allPlugins()) {
        Host host(*info);
        for (uint32_t i = 0; i < host.params->count(host.plugin); ++i) {
            clap_param_info_t p = {};
            CHECK(host.params->get_info(host.plugin, i, &p));
            double value = -1.0, back = -1.0;
            CHECK(host.params->get_value(host.plugin, p.id, &value));
            CHECK_NEAR(value, p.default_value, 1e-9);
            CHECK(value >= p.min_value && value <= p.max_value);
            char text[64] = "";
            CHECK(host.params->value_to_text(host.plugin, p.id, value, text, sizeof(text)) && text[0] != '\0');
            CHECK(host.params->text_to_value(host.plugin, p.id, text, &back));
            CHECK_NEAR(back, value, 0.02 * (p.max_value - p.min_value));
        }
        clap_param_info_t none = {};
        double value = 0.0;
        CHECK(!host.params->get_info(host.plugin, 10000, &none));
        CHECK(!host.params->get_value(host.plugin, 987654, &value));
    }
}

TEST(host_saves_and_restores_sessions) {
    for (const PluginInfo* info : allPlugins()) {
        Host a(*info);
        a.plugin->activate(a.plugin, 48000.0, 1, 64);
        for (const ParamInfo& p : info->params) a.addParam(0, p.id, p.isStepped() ? p.max : 0.37);
        Stereo audio(64);
        a.process(audio);
        const std::string saved = a.save();
        Host b(*info);
        CHECK(b.load(saved));
        CHECK(b.save() == saved);
        CHECK(!b.load("garbage"));
    }
}

TEST(host_events_are_sample_accurate) {
    Host synth(synth::info());
    synth.plugin->activate(synth.plugin, 48000.0, 1, 512);
    synth.addMidi(300, 0x90, 69, 127);
    Stereo audio(512);
    synth.process(audio);
    CHECK(peak(audio.left, 0, 300) == 0.0f);
    CHECK(peak(audio.left, 300, 512) > 0.001f);
}

TEST(host_is_asked_to_restart_when_latency_changes) {
    Host host(gate::info());
    const auto* latency = host.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
    host.plugin->activate(host.plugin, 48000.0, 1, 512);
    CHECK(latency->get(host.plugin) == 0);
    clap_id lookahead = 0;
    for (const ParamInfo& p : gate::info().params)
        if (p.key == "lookahead") lookahead = p.id;
    host.addParam(10, lookahead, 2.0);
    Stereo audio(512);
    host.process(audio);
    CHECK(host.restarts == 1);
    CHECK(latency->get(host.plugin) == 0);  // Never changes while audio runs.
    host.plugin->deactivate(host.plugin);
    host.plugin->activate(host.plugin, 48000.0, 1, 512);
    CHECK(latency->get(host.plugin) == 96);
}

TEST(host_loads_impulses_outside_the_audio_thread) {
    Host host(convolver::info());
    host.plugin->activate(host.plugin, 48000.0, 1, 512);
    host.addParam(0, 1, 4.0);
    Stereo audio(512);
    host.process(audio);
    CHECK(host.callbacks > 0);
    host.plugin->on_main_thread(host.plugin);
    for (int i = 0; i < 10; ++i) host.process(audio);
    host.plugin->on_main_thread(host.plugin);
    host.callbacks = 0;
    host.process(audio);
    CHECK(host.callbacks == 0);  // Quiet again once everything is loaded.
}

TEST(host_can_open_and_resize_the_window) {
    for (const PluginInfo* info : allPlugins()) {
        Host host(*info);
        const auto* gui = host.extension<clap_plugin_gui_t>(CLAP_EXT_GUI);
        const char* api = nullptr;
        bool floating = true;
        CHECK(gui->get_preferred_api(host.plugin, &api, &floating) && !floating);
        CHECK(gui->create(host.plugin, api, false));
        uint32_t width = 0, height = 0;
        CHECK(gui->get_size(host.plugin, &width, &height) && width > 200 && height > 100);
        uint32_t w = width * 2, h = height * 3;
        CHECK(gui->adjust_size(host.plugin, &w, &h) && w == width * 2 && h == height * 2);
        CHECK(gui->set_size(host.plugin, w, h));
        gui->destroy(host.plugin);
    }
}

int main(int argc, char** argv) { return check::runAll(argc, argv); }
