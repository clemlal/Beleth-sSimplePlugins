// SPDX-License-Identifier: MIT
// Draws every plugin window to a PNG, without a display. Used for the documentation and to look at UI changes.
#include <cstdio>
#include <string>

#include "bsp/gui/editor.hpp"
#include "rig.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include "stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

using namespace bsp;
using namespace bsp::testing;

namespace {
class NoHost final : public EditSink {
    void beginEdit(uint32_t) override {}
    void changeParam(uint32_t, double) override {}
    void endEdit(uint32_t) override {}
    void fileChosen(const std::string&) override {}
    void presetChanged() override {}
};

bool save(Editor& editor, const std::string& path) {
    Canvas canvas;
    canvas.resize(editor.width() * 2, editor.height() * 2, 2.0f);
    editor.paint(canvas);
    std::vector<unsigned char> rgb;
    for (int i = 0; i < canvas.width() * canvas.height(); ++i)
        for (const int shift : {16, 8, 0}) rgb.push_back(static_cast<unsigned char>(canvas.pixels()[i] >> shift));
    std::printf("%s\n", path.c_str());
    return stbi_write_png(path.c_str(), canvas.width(), canvas.height(), 3, rgb.data(), canvas.width() * 3) != 0;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string folder = argc > 1 ? argv[1] : ".";
    for (const PluginInfo* plugin : allPlugins()) {
        Rig rig(*plugin);
        const std::string name = plugin->id.substr(plugin->id.rfind('.') + 1);
        int page = 0;
        if (name == "eq") {
            rig.set("band1_on", 1.0);
            rig.set("band2_gain", 4.0);
            rig.set("band4_gain", -5.0);
            rig.set("band4_q", 1.8);
            rig.set("band7_gain", 3.0);
            page = 3;
        } else if (name == "echo") {
            rig.set("tap1_feedback", 55.0);
            rig.set("tap2_on", 1.0);
            rig.set("tap2_pan", 60.0);
            rig.set("tap2_level", -6.0);
        } else if (name == "transient") {
            rig.set("attack", 6.0);
            rig.set("sustain", -10.0);
        } else if (name == "phaser") {
            rig.set("offset", 60.0);
        } else if (name == "spectral") {
            rig.set("job", 2.0);
            rig.set("sensitivity", 6.0);
        } else if (name == "tune") {
            rig.set("correct", 1.0);
            rig.set("scale", 1.0);
        } else if (name == "sampler") {
            rig.load("Cello section");
        } else if (name == "surround") {
            rig.telemetry.setOutputLayout(4);
            rig.set("direction", 40.0);
            rig.set("height", 25.0);
            rig.set("distance", 85.0);
            rig.set("lfe", -6.0);
        } else if (name == "tone") {
            rig.set("on", 1.0);
        }
        rig.start();
        for (const int key : {48, 60, 63, 67}) rig.processor->midi(MidiMessage::noteOn(0, key, 100));

        NoHost host;
        PresetBank presets(*plugin, rig.params, "");
        Editor editor(*plugin, rig.params, rig.telemetry, presets, host);
        editor.setPage(page);
        std::mt19937 random(5);
        float low = 0.0f;
        double phase = 0.0, note = 57.0;
        for (int frame = 0; frame < 260; ++frame) {
            Stereo audio = noise(1600, 1.0f, random());
            for (size_t i = 0; i < audio.size(); ++i) {
                const size_t at = static_cast<size_t>(frame) * 1600 + i;
                if (name == "tune") {
                    // A singer who slides and shakes a little.
                    constexpr double kMelody[] = {57.0, 59.0, 60.0, 64.0, 62.0, 60.0};
                    const double seconds = static_cast<double>(at) / 48000.0;
                    const double wanted = kMelody[static_cast<size_t>(seconds * 1.4) % 6];
                    note += 0.0003 * (wanted - 0.2 - note);
                    phase += 440.0 * std::exp2((note + 0.3 * std::sin(34.0 * seconds) - 69.0) / 12.0) / 48000.0;
                    audio.left[i] = audio.right[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * phase));
                    continue;
                }
                // Something like a drum loop, so that meters and histories have a shape.
                const float t = static_cast<float>(at % 24000) / 24000.0f;
                low += 0.08f * (audio.left[i] - low);
                audio.left[i] = audio.right[i] = (2.2f * low + 0.15f * audio.left[i]) * std::exp(-6.0f * t);
            }
            if (name == "drums" && frame % 15 == 5)
                for (const int key : {36, 42, 46, 49}) rig.processor->noteOn(key, 0.8f);
            rig.run(audio);
            editor.tick();
        }
        if (!save(editor, folder + "/" + name + ".png")) return 1;
        if (name == "compressor") {
            editor.openPresetMenu();
            if (!save(editor, folder + "/presets.png")) return 1;
        }
    }
    return 0;
}
