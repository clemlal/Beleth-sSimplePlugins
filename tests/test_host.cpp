// SPDX-License-Identifier: MIT
// Plays the part of a CLAP host, to test the layer between the host and the processors.
#include <clap/clap.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "bsp/core/clap_adapter.hpp"
#include "bsp/gui/editor.hpp"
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
            this, [](const clap_output_events_t* l, const clap_event_header_t* e) {
                if (e->type == CLAP_EVENT_MIDI)
                    static_cast<Host*>(l->ctx)->out.push_back(*reinterpret_cast<const clap_event_midi_t*>(e));
                return true;
            }};
        clap_event_transport_t transport = {};
        transport.header = {sizeof(transport), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_IS_PLAYING;
        transport.tempo = 120.0;
        transport.song_pos_beats = std::llround(beat * CLAP_BEATTIME_FACTOR);
        clap_process_t p = {};
        p.frames_count = static_cast<uint32_t>(audio.size());
        p.audio_inputs = inputs;
        p.audio_inputs_count = ports->count(plugin, true);
        p.audio_outputs = &main;
        p.audio_outputs_count = 1;
        p.in_events = &inEvents;
        if (beat >= 0.0) p.transport = &transport;
        p.out_events = &outEvents;
        const clap_process_status status = plugin->process(plugin, &p);
        in.clear();
        if (beat >= 0.0) beat += static_cast<double>(audio.size()) * 2.0 / 48000.0;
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
    std::vector<clap_event_midi_t> out;
    double beat = -1.0;  // Negative: no transport.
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

TEST(host_can_browse_and_load_presets) {
    for (const PluginInfo* info : allPlugins()) {
        Host host(*info);
        const auto* factory =
            static_cast<const clap_preset_discovery_factory_t*>(entryGetFactory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
        int locations = 0;
        clap_preset_discovery_indexer_t indexer = {};
        indexer.indexer_data = &locations;
        indexer.declare_location = [](const clap_preset_discovery_indexer_t* i,
                                      const clap_preset_discovery_location_t* location) {
            ++*static_cast<int*>(i->indexer_data);
            return location->kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN && location->location == nullptr;
        };
        const auto* provider = factory->create(factory, &indexer, factory->get_descriptor(factory, 0)->id);
        CHECK(provider != nullptr && provider->init(provider) && locations == 1);

        std::vector<std::string> keys;
        clap_preset_discovery_metadata_receiver_t receiver = {};
        receiver.receiver_data = &keys;
        receiver.begin_preset = [](const clap_preset_discovery_metadata_receiver_t* r, const char*, const char* key) {
            static_cast<std::vector<std::string>*>(r->receiver_data)->push_back(key);
            return true;
        };
        receiver.add_plugin_id = [](const clap_preset_discovery_metadata_receiver_t*,
                                    const clap_universal_plugin_id_t*) {};
        receiver.set_flags = [](const clap_preset_discovery_metadata_receiver_t*, uint32_t) {};
        receiver.add_creator =
            receiver.set_description = [](const clap_preset_discovery_metadata_receiver_t*, const char*) {};
        CHECK(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &receiver));
        CHECK(keys.size() == info->presets.size() + 1 && std::is_sorted(keys.begin(), keys.end()));
        provider->destroy(provider);

        const auto* loader = host.extension<clap_plugin_preset_load_t>(CLAP_EXT_PRESET_LOAD);
        const std::string start = host.save();
        for (const std::string& key : keys)
            CHECK(loader->from_location(host.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key.c_str()));
        CHECK(host.save() != start);
        CHECK(!loader->from_location(host.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "999"));
        CHECK(!loader->from_location(host.plugin, CLAP_PRESET_DISCOVERY_LOCATION_FILE, "/tmp/x", nullptr));
    }
}

TEST(window_menus_work) {
    struct Sink final : EditSink {
        void beginEdit(uint32_t) override {}
        void changeParam(uint32_t id, double value) override { params->set(id, value); }
        void endEdit(uint32_t) override {}
        void fileChosen(const std::string&) override {}
        void presetChanged() override { ++presetChanges; }
        ParamStore* params = nullptr;
        int presetChanges = 0;
    } sink;
    const PluginInfo& info = eq::info();
    ParamStore params(info.params);
    Telemetry telemetry;
    PresetBank presets(info, params, "");
    sink.params = &params;
    Editor editor(info, params, telemetry, presets, sink);
    const auto click = [&editor](float x, float y) {
        editor.pointerDown({{x, y}});
        editor.pointerUp();
    };
    const float w = static_cast<float>(editor.width());
    click(w - 70.0f, 14.0f);  // The arrow to the next preset.
    CHECK(sink.presetChanges == 1 && presets.current() == 1);
    click(w - 180.0f, 14.0f);  // Opens the list...
    CHECK(sink.presetChanges == 1);
    click(w - 180.0f, 14.0f + 9.0f + 2.0f + 34.0f * 2.5f);  // ...and picks the third entry.
    CHECK(sink.presetChanges == 2 && presets.current() == 2);
    click(w - 180.0f, 14.0f);
    click(5.0f, static_cast<float>(editor.height()) - 5.0f);  // A click elsewhere only closes it.
    CHECK(sink.presetChanges == 2 && presets.current() == 2);
    click(w - 180.0f, 14.0f);
    editor.wheel({{w - 180.0f, 100.0f}}, -1000.0f);  // Down to the last entry.
    click(w - 180.0f, static_cast<float>(editor.height()) - 5.0f - 10.0f);
    CHECK(presets.current() == static_cast<int>(info.presets.size()));
}

// How the plugins name their factory presets to hosts: 000, 001...
static std::string keyOf(size_t preset) {
    const std::string number = std::to_string(preset);
    return std::string(3 - std::min<size_t>(3, number.size()), '0') + number;
}

TEST(host_is_told_when_the_sound_ends) {
    // DAWs stop a plugin, or a render, when its tail is over. Whatever is cut off then has to be too soft to hear.
    for (const PluginInfo* info : allPlugins()) {
        if (info->noteEffect) continue;
        for (size_t preset = 0; preset <= info->presets.size(); ++preset) {
            Host host(*info);
            const auto* loader = host.extension<clap_plugin_preset_load_t>(CLAP_EXT_PRESET_LOAD);
            const auto* tail = host.extension<clap_plugin_tail_t>(CLAP_EXT_TAIL);
            CHECK(loader->from_location(host.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr,
                                        keyOf(preset).c_str()));
            host.plugin->activate(host.plugin, 48000.0, 1, 512);
            const auto play = [&host](uint32_t frames, float amplitude) {
                float loudest = 0.0f;
                for (uint32_t done = 0; done < frames; done += 512) {
                    Stereo audio = noise(512, amplitude, done + 1);
                    host.process(audio);
                    loudest = std::max({loudest, peak(audio.left), peak(audio.right)});
                }
                return loudest;
            };
            if (info->receivesNotes()) host.addMidi(0, 0x90, 48, 127);
            play(24000, 0.5f);
            if (info->receivesNotes()) host.addMidi(0, 0x80, 48, 0);
            const uint32_t frames = tail->get(host.plugin);
            if (frames == std::numeric_limits<uint32_t>::max()) continue;  // Never ends, and says so.
            play(frames, 0.0f);
            const float rest = play(4800, 0.0f);
            if (rest > 3e-4f)
                std::printf("  %s, preset %zu: %.1f dB after %u samples\n", info->name.c_str(), preset,
                            static_cast<double>(gainToDb(rest)), frames);
            CHECK(rest <= 3e-4f);
        }
    }
}

TEST(host_chooses_the_speakers) {
    Host host(surround::info());
    const auto* map = host.extension<clap_plugin_surround_t>(CLAP_EXT_SURROUND);
    const auto* push = host.extension<clap_plugin_configurable_audio_ports_t>(CLAP_EXT_CONFIGURABLE_AUDIO_PORTS);
    const auto* list = host.extension<clap_plugin_audio_ports_config_t>(CLAP_EXT_AUDIO_PORTS_CONFIG);
    const auto channels = [&host] {
        clap_audio_port_info_t port = {};
        CHECK(host.ports->get(host.plugin, 0, false, &port));
        CHECK(port.in_place_pair == CLAP_INVALID_ID);
        return port.channel_count;
    };
    CHECK(channels() == 6);

    // Asked for by the number of channels, with or without names for them.
    clap_audio_port_configuration_request_t wanted[2] = {{true, 0, 2, CLAP_PORT_STEREO, nullptr},
                                                         {false, 0, 12, CLAP_PORT_SURROUND, nullptr}};
    CHECK(push->can_apply_configuration(host.plugin, wanted, 2) && channels() == 6);
    CHECK(push->apply_configuration(host.plugin, wanted, 2) && channels() == 12);
    uint8_t speakers[12] = {};
    CHECK(map->get_channel_map(host.plugin, false, 0, speakers, 12) == 12 && speakers[11] == CLAP_SURROUND_TBR);
    CHECK(map->get_channel_map(host.plugin, false, 0, speakers, 6) == 0);
    const uint8_t strange[6] = {5, 4, 3, 2, 1, 0};
    wanted[1] = {false, 0, 6, CLAP_PORT_SURROUND, strange};
    CHECK(!push->apply_configuration(host.plugin, wanted, 2) && channels() == 12);
    wanted[1] = {false, 0, 5, nullptr, nullptr};
    CHECK(!push->can_apply_configuration(host.plugin, wanted, 2));
    wanted[0].channel_count = 1;
    CHECK(!push->can_apply_configuration(host.plugin, wanted, 1));

    // Or picked from the list, but never while audio runs.
    CHECK(list->count(host.plugin) == 5 && list->select(host.plugin, 3) && channels() == 8);
    CHECK(!list->select(host.plugin, 5));
    CHECK(host.plugin->activate(host.plugin, 48000.0, 1, 256));
    CHECK(!list->select(host.plugin, 0) && channels() == 8);
    // This host only takes two of the eight channels, which must do no harm.
    Stereo audio = noise(256, 0.5f);
    CHECK(host.process(audio) != CLAP_PROCESS_ERROR && peak(audio.left) > 0.1f);
    host.plugin->deactivate(host.plugin);

    // Stereo plugins have no such choice.
    Host stereo(trim::info());
    CHECK(stereo.extension<void>(CLAP_EXT_SURROUND) == nullptr);
    CHECK(stereo.extension<void>(CLAP_EXT_CONFIGURABLE_AUDIO_PORTS) == nullptr);
}

TEST(window_opens_files) {
    struct Sink final : EditSink {
        void beginEdit(uint32_t) override {}
        void changeParam(uint32_t id, double value) override { params->set(id, value); }
        void endEdit(uint32_t) override {}
        void fileChosen(const std::string& path) override { params->setText(key, path); }
        void presetChanged() override {}
        ParamStore* params = nullptr;
        std::string key;
    } sink;
    for (const PluginInfo* info : allPlugins()) {
        if (info->fileKey.empty()) continue;
        ParamStore params(info->params);
        Telemetry telemetry;
        PresetBank presets(*info, params, "");
        sink.params = &params;
        sink.key = info->fileKey;
        Editor editor(*info, params, telemetry, presets, sink);
        CHECK(params.get(info->fileParam) > 0.0);
        editor.openFile("/somewhere/sound.wav");
        // The file is not only remembered: it also becomes the one that plays.
        CHECK(params.get(info->fileParam) == 0.0 && params.text(info->fileKey) == "/somewhere/sound.wav");
        CHECK(params.infos()[static_cast<size_t>(params.indexOf(info->fileParam))].choices[0] == "Your file");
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

TEST(host_receives_midi_on_the_exact_sample) {
    Host host(arp::info());
    const auto* notes = host.extension<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS);
    CHECK(notes->count(host.plugin, true) == 1 && notes->count(host.plugin, false) == 1);
    host.plugin->activate(host.plugin, 48000.0, 1, 512);
    host.beat = 0.1;
    host.addMidi(100, 0x90, 60, 99);
    host.addMidi(101, 0x90, 67, 88);
    const Stereo dry = noise(512, 0.5f);
    std::vector<std::pair<int64_t, clap_event_midi_t>> received;
    for (int block = 0; block < 40; ++block) {
        Stereo audio = dry;
        host.out.clear();
        host.process(audio);
        CHECK(audio.left == dry.left && audio.right == dry.right);  // Audio passes through.
        for (const clap_event_midi_t& e : host.out) received.emplace_back(block * 512 + e.header.time, e);
    }
    // Beat 0.25 is 3600 samples after beat 0.1 at 120 BPM.
    CHECK(received.size() >= 6);
    for (size_t i = 0; i < 6 && i < received.size(); ++i) {
        const auto& [time, event] = received[i];
        CHECK(time == 3600 + 6000 * static_cast<int64_t>(i / 2) + (i % 2 == 1 ? 3600 : 0));
        CHECK(event.data[0] == (i % 2 == 0 ? 0x90 : 0x80) && event.data[1] == (i / 2 % 2 == 0 ? 60 : 67));
    }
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
