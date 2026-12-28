// SPDX-License-Identifier: MIT
// Prints how much of one CPU core each plugin needs in real time at 48 kHz, with its default settings.
#include <chrono>
#include <cstdio>

#include "rig.hpp"

using namespace bsp;
using namespace bsp::testing;

int main() {
    std::printf("%-20s %10s %22s\n", "plugin", "average", "slowest 64-sample block");
    for (const PluginInfo* plugin : allPlugins()) {
        Rig rig(*plugin);
        rig.start();
        for (int key = 48; key < 56; ++key) rig.processor->noteOn(key, 0.8f);
        const Stereo source = noise(48000 * 10, 0.5f);
        Stereo audio = source;
        double total = 0.0, slowest = 0.0;
        for (size_t at = 0; at + 64 <= audio.size(); at += 64) {
            AudioBlock block;
            block.frames = 64;
            block.in[0] = block.out[0] = audio.left.data() + at;
            block.in[1] = block.out[1] = audio.right.data() + at;
            const auto begin = std::chrono::steady_clock::now();
            rig.processor->process(block);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
            total += seconds;
            slowest = std::max(slowest, seconds);
        }
        std::printf("%-20s %9.2f%% %20.1f%%\n", plugin->name.c_str(), total / 10.0 * 100.0,
                    slowest / (64.0 / 48000.0) * 100.0);
    }
    return 0;
}
