// SPDX-License-Identifier: MIT
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <thread>

#include "bsp/net/audio_link.hpp"
#include "check.hpp"
#include "rig.hpp"

using namespace bsp;
using namespace bsp::testing;

// Counts every allocation, so a test can prove that processing makes none.
static std::atomic<bool> gCounting{false};
static std::atomic<int> gAllocations{0};
void* operator new(size_t size) {
    if (gCounting.load(std::memory_order_relaxed)) ++gAllocations;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"  // GCC 11 does not see that the new above uses malloc.
#endif
void operator delete(void* p) noexcept {
    if (gCounting.load(std::memory_order_relaxed) && p != nullptr) ++gAllocations;
    std::free(p);
}
void operator delete(void* p, size_t) noexcept { operator delete(p); }

namespace {
void randomize(Rig& rig, Random& random) {
    std::uniform_real_distribution<double> t(0.0, 1.0);
    for (const ParamInfo& p : rig.params.infos()) rig.params.set(p.id, p.fromNormalized(t(random)));
}
bool allFinite(const Stereo& s) {
    for (size_t i = 0; i < s.size(); ++i)
        if (!std::isfinite(s.left[i]) || !std::isfinite(s.right[i])) return false;
    return true;
}
}  // namespace

// ---- Every plugin --------------------------------------------------------------------------------------------------

TEST(all_survive_random_settings) {
    Random random(42);
    for (const PluginInfo* plugin : allPlugins())
        for (const double rate : {44100.0, 48000.0, 192000.0}) {
            Rig rig(*plugin, rate);
            rig.start();
            for (int round = 0; round < 12; ++round) {
                randomize(rig, random);
                if (rig.processor->wantsMainThread()) rig.processor->runOnMainThread();
                rig.processor->midi(MidiMessage::noteOn(0, 40 + round * 4, 114));
                Stereo audio = noise(3000, round % 3 == 0 ? 8.0f : 0.5f, static_cast<unsigned>(round));
                rig.run(audio, 1 + random() % 700);
                if (!allFinite(audio)) std::printf("  %s\n", plugin->name.c_str());
                CHECK(allFinite(audio));
                CHECK(peak(audio.left) < 1e5f);
            }
        }
}

TEST(all_survive_sudden_changes) {
    // Every control jumps from one end to the other while the sound goes on. Nothing may feed back out of control.
    Random random(11);
    for (const PluginInfo* plugin : allPlugins()) {
        Rig rig(*plugin);
        rig.start();
        for (int round = 0; round < 400; ++round) {
            for (const ParamInfo& p : rig.params.infos())
                if (random() % 3 != 0) rig.params.set(p.id, random() % 2 == 0 ? p.min : p.max);
            if (round % 10 == 0 && rig.processor->wantsMainThread()) rig.processor->runOnMainThread();
            rig.processor->midi(MidiMessage::noteOn(0, 36 + round % 48, 100));
            Stereo audio = noise(500 + random() % 5000, 0.5f, static_cast<unsigned>(round));
            rig.run(audio);
            const bool good = allFinite(audio) && peak(audio.left) < 1000.0f && peak(audio.right) < 1000.0f;
            if (!good) std::printf("  %s: peak %g\n", plugin->name.c_str(), static_cast<double>(peak(audio.left)));
            CHECK(good);
            if (!good) break;
        }
    }
}

TEST(all_presets_sound_reasonable) {
    // At the level the presets are made for, none may explode, vanish, or jump far from the volume of the input.
    const Stereo source = programme(48000 * 3, -18.0, 2.0, 6.0);
    for (const PluginInfo* plugin : allPlugins())
        for (const Preset& preset : plugin->presets) {
            Rig rig(*plugin);
            rig.load(preset.name);
            rig.start();
            rig.processor->noteOn(48, 0.8f);
            Stereo audio = source;
            rig.run(audio, 256, &source);
            // Plucked and struck notes fade away, so instruments are judged by their first second.
            const double left = plugin->instrument ? rmsDb(audio.left, 0, 48000) : rmsDb(audio.left, 48000);
            const double right = plugin->instrument ? rmsDb(audio.right, 0, 48000) : rmsDb(audio.right, 48000);
            const double change = std::max(left, right) - (plugin->instrument ? -18.0 : rmsDb(source.left, 48000));
            // One is silent on purpose, and some wait for a file.
            const bool needsFile = std::any_of(preset.settings.begin(), preset.settings.end(),
                                               [](const Setting& setting) { return setting.text == "Your file"; });
            if (preset.name == "Silent tuner" || preset.name == "Silent, notes only" || needsFile ||
                preset.name.starts_with("Receive"))
                continue;
            const bool good = allFinite(audio) && peak(audio.left) < 1.6f && change < 6.0 &&
                              change > (plugin->instrument ? -16.0 : -14.0);
            if (!good)
                std::printf("  %s, %s: %+.1f dB, peak %.2f\n", plugin->name.c_str(), preset.name.c_str(), change,
                            static_cast<double>(peak(audio.left)));
            CHECK(good);
        }
}

TEST(all_never_allocate_while_processing) {
    Random random(7);
    for (const PluginInfo* plugin : allPlugins()) {
        Rig rig(*plugin);
        rig.start();
        Stereo audio = noise(20000, 0.5f);
        randomize(rig, random);
        gAllocations = 0;
        gCounting = true;
        rig.processor->midi(MidiMessage::noteOn(0, 60, 127));
        rig.run(audio, 128);
        rig.processor->midi(MidiMessage::noteOff(0, 60));
        rig.processor->reset();
        gCounting = false;
        if (gAllocations != 0) std::printf("  %s: %d\n", plugin->name.c_str(), gAllocations.load());
        CHECK(gAllocations == 0);
    }
}

// The size of the host's buffer must not change the sound.
TEST(all_ignore_the_block_size) {
    for (const PluginInfo* plugin : allPlugins()) {
        Rig a(*plugin), b(*plugin);
        a.start();
        b.start();
        a.processor->noteOn(57, 0.8f);
        b.processor->noteOn(57, 0.8f);
        Stereo x = noise(12000, 0.4f), y = x;
        a.run(x, 512);
        b.run(y, 33);
        double worst = 0.0;
        for (size_t i = 0; i < x.size(); ++i)
            worst = std::max(worst, static_cast<double>(std::fabs(x.left[i] - y.left[i])));
        if (worst > 1e-4) std::printf("  %s\n", plugin->name.c_str());
        CHECK_NEAR(worst, 0.0, 1e-4);
    }
}

TEST(all_effects_stay_silent_with_silence) {
    for (const PluginInfo* plugin : allPlugins()) {
        Rig rig(*plugin);
        rig.start();
        Stereo audio(9600);
        rig.run(audio);
        CHECK(peak(audio.left) == 0.0f && peak(audio.right) == 0.0f);
    }
}

TEST(all_report_their_real_latency) {
    for (const PluginInfo* plugin : {&gate::info(), &compressor::info(), &limiter::info()})
        for (const double choice : {0.0, 1.0, 3.0}) {
            Rig rig(*plugin);
            rig.set("lookahead", choice);
            if (plugin == &gate::info()) rig.set("threshold", -80.0);
            if (plugin == &limiter::info()) rig.set("true_peak", choice > 0.0 ? 1.0 : 0.0);
            rig.start();
            Stereo audio(4096);
            audio.left[1000] = 0.25f;
            rig.run(audio);
            size_t loudest = 0;
            for (size_t i = 0; i < audio.size(); ++i)
                if (std::fabs(audio.left[i]) > std::fabs(audio.left[loudest])) loudest = i;
            CHECK(loudest - 1000 == rig.processor->latency(48000.0));
        }
    // Everything else has none, except where the job cannot be done without.
    for (const PluginInfo* plugin : allPlugins()) {
        if (plugin == &limiter::info()) continue;
        const bool needsSome = plugin == &saturator::info() || plugin == &pitch::info() || plugin == &spectral::info();
        Rig rig(*plugin);
        CHECK((rig.processor->latency(48000.0) > 0) == needsSome);
        if (!needsSome) continue;
        // A short bump, smooth enough to pass through any filter in one piece.
        rig.start();
        const uint32_t latency = rig.processor->latency(48000.0);
        Stereo audio(latency + 9600);
        for (size_t i = 0; i < audio.size(); ++i) {
            const double t = (static_cast<double>(i) - 4800.0) / 24.0;
            audio.left[i] = audio.right[i] = 0.2f * static_cast<float>(std::exp(-t * t));
        }
        rig.run(audio);
        const auto loudest = std::max_element(audio.left.begin(), audio.left.end()) - audio.left.begin();
        CHECK_NEAR(static_cast<double>(loudest) - 4800.0, static_cast<double>(latency), 1.0);
    }
}

// ---- One by one ----------------------------------------------------------------------------------------------------

TEST(trim_is_transparent_by_default) {
    Rig rig(trim::info());
    rig.start();
    const Stereo before = noise(1000, 0.9f);
    Stereo after = before;
    rig.run(after);
    CHECK(before.left == after.left && before.right == after.right);
}

TEST(trim_controls) {
    const auto process = [](std::initializer_list<std::pair<const char*, double>> settings) {
        Rig rig(trim::info());
        for (const auto& [key, value] : settings) rig.set(key, value);
        rig.start();
        Stereo s(1);
        s.left[0] = 0.5f;
        s.right[0] = 0.25f;
        rig.run(s);
        return std::pair<float, float>(s.left[0], s.right[0]);
    };
    CHECK_NEAR(process({{"gain", 6.0206}}).first, 1.0, 1e-4);
    CHECK(process({{"gain", -60.0}}).first == 0.0f);
    CHECK_NEAR(process({{"swap", 1}}).first, 0.25, 1e-6);
    CHECK_NEAR(process({{"width", 0}}).first, 0.375, 1e-6);
    CHECK_NEAR(process({{"width", 0}}).second, 0.375, 1e-6);
    CHECK_NEAR(process({{"balance", 100}}).first, 0.0, 1e-6);
    CHECK_NEAR(process({{"balance", 100}}).second, 0.25, 1e-6);
    CHECK_NEAR(process({{"invert_right", 1}}).second, -0.25, 1e-6);
}

TEST(gate_opens_and_closes) {
    Rig rig(gate::info());
    rig.set("threshold", -30.0);
    rig.start();
    Stereo quiet = sine(24000, 500.0, 0.01f);  // -40 dB
    rig.run(quiet);
    CHECK(peak(quiet.left) < 1e-5f);
    Stereo loud = sine(24000, 500.0, 0.1f);  // -20 dB
    rig.run(loud);
    CHECK_NEAR(peak(loud.left, 12000), 0.1, 1e-4);
    Stereo after = sine(48000, 500.0, 0.01f);
    rig.run(after);
    CHECK(peak(after.left, 40000) < 1e-4f);
}

TEST(gate_listens_to_the_sidechain) {
    Rig rig(gate::info());
    rig.set("source", 1.0);
    rig.start();
    Stereo track = sine(24000, 500.0, 0.5f);
    const Stereo silentKey(24000);
    rig.run(track, 256, &silentKey);
    CHECK(peak(track.left) < 1e-3f);
    Stereo again = sine(24000, 500.0, 0.5f);
    const Stereo loudKey = sine(24000, 100.0, 0.5f);
    rig.run(again, 256, &loudKey);
    CHECK_NEAR(peak(again.left, 12000), 0.5, 1e-3);
}

TEST(echo_lands_on_the_exact_sample) {
    Rig rig(echo::info());
    rig.set("tap1_time", 100.0);
    rig.set("tap1_feedback", 50.0);
    rig.set("wet", 0.0);
    rig.start();
    Stereo s = impulse(20000);
    rig.run(s);
    CHECK_NEAR(s.left[0], 1.0, 1e-6);
    CHECK_NEAR(s.left[4800], 1.0, 1e-4);
    CHECK_NEAR(s.left[9600], 0.5, 1e-4);
    CHECK_NEAR(s.left[14400], 0.25, 1e-4);
    CHECK_NEAR(peak(s.left, 1, 4800), 0.0, 1e-6);
}

TEST(echo_follows_the_tempo) {
    Rig rig(echo::info());
    rig.tempo = 90.0;
    rig.set("tap1_sync", 1.0);
    rig.set("tap1_note", 5.0);  // 1/8 at 90 bpm is a third of a second.
    rig.set("tap1_feedback", 0.0);
    rig.set("wet", 0.0);
    rig.start();
    Stereo warmUp(4800);
    rig.run(warmUp);
    Stereo s = impulse(20000);
    rig.run(s);
    CHECK_NEAR(s.left[16000], 1.0, 1e-3);
}

TEST(compressor_reaches_its_curve) {
    Rig rig(compressor::info());
    rig.set("threshold", -20.0);
    rig.set("ratio", 4.0);
    rig.set("knee", 0.0);
    rig.set("attack", 1.0);
    rig.set("release", 500.0);
    rig.start();
    Stereo s = sine(96000, 1000.0, dbToGain(-8.0f));
    rig.run(s);
    // 12 dB over the threshold at 4:1 leaves 3 dB. The release ripple allows a little error.
    CHECK_NEAR(gainToDb(peak(s.left, 90000)), -17.0, 0.4);
    Rig off(compressor::info());
    off.set("mix", 0.0);
    off.start();
    const Stereo before = noise(2000, 1.0f);
    Stereo after = before;
    off.run(after);
    CHECK(before.left == after.left);
}

// The notes next to the presets promise these amounts.
TEST(compressor_presets_reduce_as_described) {
    const auto reduction = [](const char* preset, const Stereo& source) {
        Rig rig(compressor::info());
        rig.load(preset);
        rig.set("auto_makeup", 0.0);
        rig.set("makeup", 0.0);
        rig.start();
        Stereo audio = source;
        rig.run(audio, 256, &source);
        return rmsDb(source.left, 48000) - rmsDb(audio.left, 48000);
    };
    const Stereo voice = programme(48000 * 4, -18.0, 3.0, 18.0), mix = programme(48000 * 4, -18.0, 2.0, 6.0);
    CHECK_NEAR(reduction("Voice, even level", voice), 4.5, 1.5);
    CHECK_NEAR(reduction("Mix glue", mix), 1.5, 1.0);
    CHECK_NEAR(reduction("Duck under the sidechain", voice), 9.0, 2.0);
}

TEST(limiter_never_exceeds_the_ceiling) {
    Random random(11);
    for (int lookahead = 0; lookahead < 4; ++lookahead)
        for (const double release : {1.0, 80.0, 2000.0}) {
            Rig rig(limiter::info());
            rig.set("lookahead", lookahead);
            rig.set("release", release);
            rig.set("ceiling", -6.0);
            rig.set("gain", 18.0);
            rig.start();
            Stereo s = noise(48000, 0.2f, static_cast<unsigned>(random()));
            for (int i = 0; i < 40; ++i) s.left[random() % s.size()] = 4.0f;
            rig.run(s);
            CHECK(peak(s.left) <= dbToGain(-6.0f) * 1.000001f);
            CHECK(peak(s.right) <= dbToGain(-6.0f) * 1.000001f);
            CHECK(peak(s.left) > dbToGain(-7.0f));
        }
}

TEST(limiter_leaves_quiet_signals_alone) {
    Rig rig(limiter::info());
    rig.start();
    const Stereo before = noise(4000, 0.5f);
    Stereo after = before;
    rig.run(after);
    const uint32_t latency = rig.processor->latency(48000.0);
    for (size_t i = latency; i < 4000; ++i) CHECK_NEAR(after.left[i], before.left[i - latency], 1e-6);
}

TEST(limiter_true_peak) {
    // A sine at a quarter of the sample rate, sampled between its peaks, hides 3 dB from a plain peak meter.
    const auto truePeakDb = [](const std::vector<float>& x) {
        double highest = 0.0;
        for (size_t n = 2000; n + 2000 < x.size(); n += 1)
            for (int phase = 0; phase < 8; ++phase) {
                double sum = 0.0;
                for (int k = -32; k < 32; ++k) {
                    const double t = k - phase / 8.0;
                    const double sinc = t == 0.0 ? 1.0 : std::sin(kPi * t) / (kPi * t);
                    sum += static_cast<double>(x[n + static_cast<size_t>(k + 32) - 32]) * sinc *
                           (0.5 + 0.5 * std::cos(kPi * t / 33.0));
                }
                highest = std::max(highest, std::fabs(sum));
            }
        return 20.0 * std::log10(highest);
    };
    Stereo input(12000);
    for (size_t i = 0; i < input.size(); ++i)
        input.left[i] = input.right[i] =
            1.2f * static_cast<float>(std::sin(kPi / 2.0 * static_cast<double>(i) + kPi / 4.0));
    for (const bool on : {false, true}) {
        Rig rig(limiter::info());
        rig.set("ceiling", -1.0);
        rig.set("true_peak", on ? 1.0 : 0.0);
        rig.start();
        Stereo s = input;
        rig.run(s);
        if (on)
            CHECK(truePeakDb(s.left) < -0.8);
        else
            CHECK(truePeakDb(s.left) > 1.0);
    }
}

TEST(eq_measures_as_drawn) {
    const auto gainAt = [](Rig& rig, double hz) {
        rig.start();
        Stereo s = sine(48000, hz, 0.1f);
        rig.run(s);
        return toneDb(s.left, hz, 48000.0, 9600) + 20.0;
    };
    Rig bell(eq::info());
    bell.set("band4_freq", 1000.0);
    bell.set("band4_gain", 9.0);
    bell.set("band4_q", 1.0);
    CHECK_NEAR(gainAt(bell, 1000.0), 9.0, 0.02);
    CHECK_NEAR(gainAt(bell, 200.0), 0.435, 0.02);  // From the analogue formula.
    CHECK_NEAR(gainAt(bell, 15000.0), 0.0, 0.05);
    Rig cut(eq::info());
    cut.set("band1_on", 1.0);
    cut.set("band1_type", 4.0);  // Low cut, 24 dB per octave.
    cut.set("band1_freq", 200.0);
    cut.set("band1_q", std::sqrt(0.5));
    CHECK_NEAR(gainAt(cut, 200.0), -3.01, 0.02);
    CHECK_NEAR(gainAt(cut, 50.0), -48.16, 0.1);
    CHECK_NEAR(gainAt(cut, 2000.0), 0.0, 0.02);
}

TEST(eq_flat_is_transparent) {
    Rig rig(eq::info());
    rig.start();
    const Stereo before = noise(1000, 0.9f);
    Stereo after = before;
    rig.run(after);
    CHECK(before.left == after.left);
}

TEST(reverb_decays_in_the_time_shown) {
    for (const double decay : {0.6, 2.0, 5.0}) {
        Rig rig(reverb::info());
        rig.set("decay", decay);
        rig.set("damping", 0.0);
        rig.set("dry", -60.0);
        rig.set("wet", 0.0);
        rig.start();
        const auto frames = static_cast<size_t>(decay * 48000.0);
        Stereo s = impulse(frames);
        rig.run(s);
        // Slope between 20% and 80% of the decay, scaled to 60 dB.
        const auto at = [&](double t) {
            const auto from = static_cast<size_t>(t * static_cast<double>(frames));
            return rmsDb(s.left, from, from + frames / 10);
        };
        const double measured = decay * 0.6 * 60.0 / (at(0.2) - at(0.8));
        CHECK_NEAR(measured / decay, 1.0, 0.12);
    }
}

TEST(multiband_is_flat_when_idle) {
    Rig rig(multiband::info());
    for (const char* band : {"low_", "lowmid_", "highmid_", "high_"}) rig.set(std::string(band) + "compress", 0.0);
    rig.start();
    for (const double hz : {40.0, 120.0, 400.0, 1000.0, 2200.0, 5000.0, 12000.0}) {
        Stereo s = sine(48000, hz, 0.5f);
        rig.run(s);
        CHECK_NEAR(toneDb(s.left, hz, 48000.0, 9600), -6.02, 0.03);
    }
}

TEST(multiband_glue_stays_gentle) {
    Rig rig(multiband::info());
    rig.load("Master glue");
    rig.start();
    const Stereo mix = programme(48000 * 4, -18.0, 2.0, 6.0);
    Stereo audio = mix;
    rig.run(audio);
    CHECK_NEAR(rmsDb(mix.left, 48000) - rmsDb(audio.left, 48000), 1.5, 0.75);
}

TEST(multiband_solo_isolates_a_band) {
    Rig rig(multiband::info());
    rig.set("low_solo", 1.0);
    rig.set("low_compress", 0.0);
    rig.start();
    Stereo low = sine(48000, 40.0, 0.5f), high = sine(48000, 5000.0, 0.5f);
    rig.run(low);
    rig.run(high);
    CHECK_NEAR(toneDb(low.left, 40.0, 48000.0, 9600), -6.02, 0.3);
    CHECK(toneDb(high.left, 5000.0, 48000.0, 9600) < -80.0);
}

TEST(synth_plays_in_tune) {
    for (const auto& [key, hz] : {std::pair<int, double>{69, 440.0}, {60, 261.6256}, {33, 55.0}}) {
        Rig rig(synth::info());
        rig.set("sustain", 0.0);
        rig.start();
        rig.processor->noteOn(key, 1.0f);
        Stereo s(48000 * 4);  // Long enough to tell 55 Hz from 56.65 Hz.
        rig.run(s);
        CHECK_NEAR(toneDb(s.left, hz, 48000.0, 4800), 20.0 * std::log10(0.25), 0.1);
        CHECK(toneDb(s.left, hz * 1.03, 48000.0, 4800) < -40.0);
        rig.processor->noteOff(key);
        Stereo after(48000);
        rig.run(after);
        CHECK(peak(after.left, 40000) < 1e-4f);
    }
}

TEST(synth_waves_add_up) {
    // Fundamentals of the four waves at full level, from their Fourier series.
    const std::pair<const char*, double> waves[] = {
        {"sine", 1.0}, {"triangle", 8.0 / (kPi * kPi)}, {"saw", 2.0 / kPi}, {"square", 4.0 / kPi}};
    const auto fundamental = [&waves](unsigned used) {
        Rig rig(synth::info());
        for (unsigned w = 0; w < 4; ++w) rig.set(waves[w].first, (used >> w) & 1u ? 0.0 : -60.0);
        rig.set("sustain", 0.0);
        rig.start();
        rig.processor->noteOn(69, 1.0f);
        Stereo audio(48000);
        rig.run(audio);
        return std::pow(10.0, toneDb(audio.left, 440.0, 48000.0, 9600) / 20.0) * 4.0;  // One voice plays at -12 dB.
    };
    for (unsigned used = 1; used < 16; ++used) {
        double expected = 0.0;
        for (unsigned w = 0; w < 4; ++w) expected += (used >> w) & 1u ? waves[w].second : 0.0;
        CHECK_NEAR(fundamental(used), expected, 0.01);
    }
}

TEST(synth_saw_aliasing_matches_theory) {
    Rig rig(synth::info());
    rig.set("sine", -60.0);
    rig.set("saw", 0.0);
    rig.set("sustain", 0.0);
    rig.start();
    rig.processor->noteOn(96, 1.0f);  // 2093 Hz
    Stereo s(48000);
    rig.run(s);
    const double fundamental = 440.0 * std::exp2(27.0 / 12.0);
    const double base = toneDb(s.left, fundamental, 48000.0, 4800);
    for (int harmonic = 12; harmonic <= 22; ++harmonic) {
        const double folded = 48000.0 - harmonic * fundamental, x = kPi * harmonic * fundamental / 48000.0;
        const double actual = toneDb(s.left, folded, 48000.0, 4800) - base;
        // A two-point polyBLEP weighs harmonics by sinc squared.
        CHECK_NEAR(actual, 40.0 * std::log10(std::fabs(std::sin(x) / x)) - 20.0 * std::log10(harmonic), 0.5);
        if (folded < 15000.0) CHECK(actual < -40.0);
    }
}

TEST(convolver_has_no_latency_and_steady_loudness) {
    const int spaces = static_cast<int>(convolver::info().params[0].choices.size());
    CHECK(spaces >= 6);
    for (int space = 1; space < spaces; ++space) {
        Rig rig(convolver::info());
        rig.set("impulse", space);
        rig.set("dry", -60.0);
        rig.set("wet", 0.0);
        rig.start();
        Stereo first = impulse(4800);
        rig.run(first);
        CHECK(peak(first.left, 0, 480) > 0.001f);
        rig.processor->reset();
        Stereo s = noise(48000 * 6, 0.5f);
        const double before = rmsDb(s.left);
        rig.run(s, 512);
        CHECK_NEAR(std::max(rmsDb(s.left, 48000 * 5), rmsDb(s.right, 48000 * 5)), before, 1.5);
    }
}

TEST(convolver_changes_space_without_a_click) {
    Rig rig(convolver::info());
    rig.set("dry", -60.0);
    rig.set("wet", 0.0);
    rig.start();
    Stereo a = sine(48000, 200.0, 0.2f);
    rig.run(a);
    rig.set("impulse", 3.0);
    CHECK(rig.processor->wantsMainThread());
    rig.processor->runOnMainThread();
    Stereo b(24000);
    for (size_t i = 0; i < b.size(); ++i)
        b.left[i] = b.right[i] =
            0.2f * static_cast<float>(std::sin(2.0 * kPi * 200.0 * static_cast<double>(i + 48000) / 48000.0));
    rig.run(b);
    float jump = std::fabs(b.left[0] - a.left.back());
    for (size_t i = 1; i < b.size(); ++i) jump = std::max(jump, std::fabs(b.left[i] - b.left[i - 1]));
    CHECK(jump < 0.05f);
    CHECK(rig.processor->wantsMainThread());  // The old engine is waiting to be freed.
    rig.processor->runOnMainThread();
    CHECK(!rig.processor->wantsMainThread());
}

// Frequency of a clean tone around a moment, in Hz, from the time between its upward zero crossings.
static double toneHz(const std::vector<float>& x, size_t from, double rate = 48000.0) {
    double first = -1.0, last = -1.0;
    int periods = -1;
    for (size_t i = from; i + 1 < x.size() && periods < 4; ++i) {
        if (x[i] >= 0.0f || x[i + 1] < 0.0f) continue;
        const double at = static_cast<double>(i) + static_cast<double>(x[i] / (x[i] - x[i + 1]));
        if (first < 0.0) first = at;
        last = at;
        ++periods;
    }
    return periods < 1 ? 0.0 : periods * rate / (last - first);
}

TEST(chorus_vibrato_moves_as_described) {
    Rig rig(chorus::info());
    rig.load("Vibrato");
    rig.start();
    Stereo audio = sine(48000, 1000.0, 0.5f);
    rig.run(audio);
    double highest = 0.0, lowest = 1e9;
    for (size_t at = 4800; at < 43000; at += 50) {
        highest = std::max(highest, toneHz(audio.left, at));
        lowest = std::min(lowest, toneHz(audio.left, at));
    }
    CHECK_NEAR(1200.0 * std::log2(highest / 1000.0), 40.0, 4.0);
    CHECK_NEAR(1200.0 * std::log2(lowest / 1000.0), -40.0, 4.0);
}

TEST(chorus_comb_and_stability) {
    // One still copy, 1 ms late and as loud as the original, removes 500 Hz and doubles 1 kHz.
    for (const auto& [hz, wanted] : {std::pair{500.0, -300.0}, {1000.0, 0.0}}) {
        Rig rig(chorus::info());
        for (const auto& [key, value] :
             {std::pair{"voices", 1.0}, {"delay", 1.0}, {"depth", 0.0}, {"dry", 0.0}, {"wet", 0.0}})
            rig.set(key, value);
        rig.start();
        Stereo audio = sine(48000, hz, 0.5f);
        rig.run(audio);
        const double db = toneDb(audio.left, hz, 48000.0, 4800);
        CHECK(wanted < -100.0 ? db < -60.0 : std::fabs(db - wanted) < 0.05);
    }
    for (const double feedback : {-95.0, 95.0}) {
        Rig rig(chorus::info());
        rig.set("voices", 6.0);
        rig.set("feedback", feedback);
        rig.start();
        Stereo audio = noise(48000 * 8, 0.25f);
        rig.run(audio);
        CHECK(peak(audio.left) < 6.0f);
    }
}

TEST(phaser_notches_are_where_theory_puts_them) {
    // Four stages turn the phase by 180 and 540 degrees at tan(22.5) and tan(67.5) times the corner frequency.
    const double corner = std::tan(kPi * 1000.0 / 48000.0);
    for (const double ratio : {std::tan(kPi / 8.0), std::tan(3.0 * kPi / 8.0), 1.0}) {
        Rig rig(phaser::info());
        rig.set("from", 1000.0);
        rig.set("to", 1000.0);
        rig.start();
        const double hz = std::atan(corner * ratio) * 48000.0 / kPi;
        Stereo audio = sine(48000, hz, 0.5f);
        rig.run(audio);
        const double db = toneDb(audio.left, hz, 48000.0, 4800);
        CHECK(ratio == 1.0 ? std::fabs(db + 6.02) < 0.05 : db < -60.0);
    }
}

TEST(phaser_stays_stable) {
    for (const double feedback : {-90.0, 90.0}) {
        Rig rig(phaser::info());
        rig.set("stages", 5.0);
        rig.set("feedback", feedback);
        rig.set("rate", 10.0);
        rig.set("mix", 100.0);
        rig.start();
        Stereo audio = noise(48000 * 4, 0.25f);
        rig.run(audio);
        CHECK(peak(audio.left) < 3.0f);
        CHECK(rmsDb(audio.left, 48000) < -10.0);
    }
}

TEST(tremolo_shapes) {
    Rig rig(tremolo::info());
    rig.set("rate", 2.0);
    rig.set("depth", 80.0);
    rig.set("offset", 180.0);
    rig.start();
    Stereo audio(48000);
    for (size_t i = 0; i < audio.size(); ++i) audio.left[i] = audio.right[i] = 1.0f;
    rig.run(audio);
    float highest = 0.0f, lowest = 1.0f, worst = 0.0f;
    for (size_t i = 0; i < audio.size(); ++i) {
        highest = std::max(highest, audio.left[i]);
        lowest = std::min(lowest, audio.left[i]);
        worst = std::max(worst, std::fabs(audio.left[i] + audio.right[i] - 1.2f));
    }
    CHECK_NEAR(highest, 1.0, 1e-3);
    CHECK_NEAR(lowest, 0.2, 1e-3);
    CHECK_NEAR(worst, 0.0, 1e-3);  // Panning keeps the sum of both sides steady.
}

TEST(tremolo_follows_the_song) {
    // Square eighths: on for the first sixteenth, off for the second, wherever the song is.
    for (const double start : {0.0, 8.25}) {
        Rig rig(tremolo::info());
        rig.load("Sixteenth note gate");
        rig.set("output", 0.0);
        rig.start();
        AudioBlock block;
        std::vector<float> ones(9000, 1.0f), left(9000), right(9000);
        block.in[0] = block.in[1] = ones.data();
        block.out[0] = left.data();
        block.out[1] = right.data();
        block.frames = 9000;  // A sixteenth lasts 6000 samples at 120 beats per minute.
        block.playing = true;
        block.beat = start;
        rig.processor->process(block);
        CHECK_NEAR(left[5900], start == 0.0 ? 1.0 : 0.0, 0.01);
        CHECK_NEAR(left[6500], start == 0.0 ? 0.0 : 1.0, 0.01);
    }
}

TEST(saturator_is_clean_at_low_level_and_keeps_the_volume) {
    Rig quiet(saturator::info());
    quiet.set("drive", 0.0);
    quiet.set("match", 0.0);
    quiet.start();
    Stereo audio = sine(48000, 1000.0, 0.01f);
    quiet.run(audio);
    CHECK_NEAR(toneDb(audio.left, 1000.0, 48000.0, 4800), -40.0, 0.01);
    CHECK(toneDb(audio.left, 3000.0, 48000.0, 4800) < -110.0);

    for (const double shape : {0.0, 1.0})
        for (const double drive : {0.0, 12.0, 24.0, 40.0})
            for (const double even : {0.0, 80.0}) {
                Rig rig(saturator::info());
                rig.set("shape", shape);
                rig.set("drive", drive);
                rig.set("even", even);
                rig.start();
                audio = sine(48000, 200.0, 0.25f);
                const double before = rmsDb(audio.left, 9600);
                rig.run(audio);
                CHECK_NEAR(rmsDb(audio.left, 9600), before, 0.3);
            }
}

TEST(saturator_harmonics) {
    for (const double even : {0.0, 60.0}) {
        Rig rig(saturator::info());
        rig.set("drive", 12.0);
        rig.set("even", even);
        rig.start();
        Stereo audio = sine(48000, 500.0, 0.25f);
        rig.run(audio);
        const double second = toneDb(audio.left, 1000.0, 48000.0, 9600),
                     third = toneDb(audio.left, 1500.0, 48000.0, 9600);
        CHECK(third > -45.0);
        CHECK(even > 0.0 ? second > -35.0 : second < -100.0);
    }
}

TEST(saturator_aliasing_is_low) {
    // The harmonics of 5 kHz are multiples of 5 kHz. Everything else that is a multiple of 1 kHz has folded back.
    for (const double shape : {0.0, 1.0, 2.0}) {
        Rig rig(saturator::info());
        rig.set("shape", shape);
        rig.set("drive", shape == 2.0 ? 12.0 : 24.0);
        rig.set("match", 0.0);
        rig.start();
        Stereo audio = sine(48000, 5000.0, 0.5f);
        rig.run(audio);
        double worst = -300.0;
        for (int hz = 1000; hz < 20000; hz += 1000)
            if (hz % 5000 != 0) worst = std::max(worst, toneDb(audio.left, hz, 48000.0, 9600));
        // Hard clipping this far is nearly a square wave. Its 37th harmonic is the first to fold back, at about -60 dB.
        CHECK(worst < (shape == 1.0 ? -60.0 : -75.0));
    }
}

TEST(transient_moves_attack_and_sustain) {
    // A drum-like burst: a loud start, then a quieter ring.
    const auto hit = [](const char* key, double db) {
        Rig rig(transient::info());
        rig.set(key, db);
        rig.start();
        Stereo audio = sine(48000, 400.0, 1.0f);
        for (size_t i = 0; i < audio.size(); ++i) {
            const auto t = static_cast<float>(i) / 48000.0f - 0.2f;
            audio.left[i] *= t < 0.0f ? 0.0f : 0.5f * std::exp(-8.0f * t);
            audio.right[i] = audio.left[i];
        }
        rig.run(audio);
        return std::pair{rmsDb(audio.left, 9700, 10000), rmsDb(audio.left, 21000, 26000)};
    };
    const auto plain = hit("attack", 0.0), punch = hit("attack", 9.0), dry = hit("sustain", -12.0);
    CHECK_NEAR(punch.first - plain.first, 9.0, 1.0);
    CHECK_NEAR(punch.second - plain.second, 0.0, 0.5);
    CHECK_NEAR(dry.first - plain.first, 0.0, 0.5);
    CHECK(dry.second - plain.second < -6.0 && dry.second - plain.second > -12.1);
}

TEST(transient_leaves_steady_sound_alone) {
    for (const double hz : {45.0, 80.0, 1000.0}) {
        Rig rig(transient::info());
        rig.set("attack", 15.0);
        rig.set("sustain", 24.0);
        rig.start();
        Stereo audio = sine(48000 * 3, hz, 0.3f);
        rig.run(audio);
        CHECK_NEAR(toneDb(audio.left, hz, 48000.0, 96000), 20.0 * std::log10(0.3), 0.1);
        CHECK(toneDb(audio.left, 3.0 * hz, 48000.0, 96000) < -60.0);
    }
}

TEST(tone_levels_are_exact) {
    const auto play = [](std::initializer_list<std::pair<const char*, double>> settings, double seconds) {
        Rig rig(tone::info());
        rig.set("on", 1.0);
        for (const auto& [key, value] : settings) rig.set(key, value);
        rig.start();
        Stereo audio(static_cast<size_t>(seconds * 48000.0));
        rig.run(audio);
        return audio;
    };
    CHECK_NEAR(toneDb(play({}, 1.0).left, 1000.0, 48000.0), -20.0, 0.01);
    CHECK_NEAR(rmsDb(play({{"signal", 4.0}}, 5.0).left), -20.0, 0.1);
    const Stereo pink = play({{"signal", 5.0}, {"sides", 3.0}}, 20.0);
    CHECK_NEAR(rmsDb(pink.left), -20.0, 0.5);
    for (size_t i = 0; i < 1000; ++i) CHECK(pink.left[i] == -pink.right[i]);
    // The same energy in every octave.
    FftBands bands(pink.left);
    for (const double hz : {40.0, 160.0, 640.0, 2560.0, 10240.0})
        CHECK_NEAR(bands.octaveDb(hz), bands.octaveDb(1280.0), 0.8);
    // Half way through, a sweep is at the geometric middle of its range.
    CHECK_NEAR(toneHz(play({{"signal", 6.0}, {"sweep", 10.0}}, 6.0).left, 240000), std::sqrt(20.0 * 20000.0), 3.0);
}

namespace {
// Steps of a 1 kHz tone on both sides: level in dB, then length in seconds.
Stereo toneSteps(std::initializer_list<std::pair<double, double>> parts) {
    size_t frames = 0;
    for (const auto& part : parts) frames += static_cast<size_t>(part.second * 48000.0);
    Stereo s = sine(frames, 1000.0, 1.0f);
    size_t at = 0;
    for (const auto& [db, seconds] : parts)
        for (const size_t end = at + static_cast<size_t>(seconds * 48000.0); at < end; ++at) {
            s.left[at] *= static_cast<float>(std::pow(10.0, db / 20.0));
            s.right[at] = s.left[at];
        }
    return s;
}
}  // namespace

// Test signals of EBU Tech 3341, with the tolerance it asks for.
TEST(meter_reads_like_ebu_3341) {
    const auto loudness = [](Stereo audio, size_t reading) {
        Rig rig(meter::info());
        rig.start();
        rig.run(audio, 480);
        return static_cast<double>(rig.telemetry.meter(reading));
    };
    for (const size_t reading : {0u, 1u, 2u}) {
        CHECK_NEAR(loudness(toneSteps({{-23.0, 20.0}}), reading), -23.0, 0.1);
        CHECK_NEAR(loudness(toneSteps({{-33.0, 20.0}}), reading), -33.0, 0.1);
    }
    CHECK_NEAR(loudness(toneSteps({{-36.0, 10.0}, {-23.0, 60.0}, {-36.0, 10.0}}), 2), -23.0, 0.1);
    CHECK_NEAR(loudness(toneSteps({{-72.0, 10.0}, {-36.0, 10.0}, {-23.0, 60.0}, {-36.0, 10.0}, {-72.0, 10.0}}), 2),
               -23.0, 0.1);
    CHECK_NEAR(loudness(toneSteps({{-26.0, 20.0}, {-20.0, 20.1}, {-26.0, 20.0}}), 2), -23.0, 0.1);
    // A quarter of the sample rate, sampled between its peaks.
    Stereo between(48000);
    for (size_t i = 0; i < between.size(); ++i)
        between.left[i] = between.right[i] =
            0.5f * static_cast<float>(std::sin(kPi * 0.5 * static_cast<double>(i) + kPi / 4.0));
    const double truePeak = loudness(between, 4);
    CHECK(truePeak > -6.02 - 0.4 && truePeak < -6.02 + 0.2);
}

TEST(meter_range_like_ebu_3342) {
    const auto range = [](Stereo audio) {
        Rig rig(meter::info());
        rig.start();
        rig.run(audio, 480);
        return static_cast<double>(rig.telemetry.meter(3));
    };
    CHECK_NEAR(range(toneSteps({{-20.0, 20.0}, {-30.0, 20.0}})), 10.0, 1.0);
    CHECK_NEAR(range(toneSteps({{-20.0, 20.0}, {-15.0, 20.0}})), 5.0, 1.0);
    CHECK_NEAR(range(toneSteps({{-40.0, 20.0}, {-20.0, 20.0}})), 20.0, 1.0);
    CHECK_NEAR(range(toneSteps({{-50.0, 20.0}, {-35.0, 20.0}, {-20.0, 20.0}, {-35.0, 20.0}, {-50.0, 20.0}})), 15.0,
               1.0);
}

TEST(meter_reads_correlation_and_starts_again) {
    Rig rig(meter::info());
    rig.start();
    Stereo audio = sine(96000, 300.0, 0.5f);
    for (float& v : audio.right) v = -v;
    const Stereo before = audio;
    rig.run(audio);
    CHECK(audio.left == before.left && audio.right == before.right);
    CHECK_NEAR(rig.telemetry.meter(5), -1.0, 0.01);
    CHECK(rig.telemetry.meter(2) > -10.0f);
    rig.set("measure", 0.0);
    Stereo pause(4800);
    rig.run(pause);
    CHECK(rig.telemetry.meter(2) > -10.0f);  // The result stays to be read.
    rig.set("measure", 1.0);
    rig.run(pause);
    CHECK(rig.telemetry.meter(2) < -100.0f);
}

TEST(pitch_moves_tones_exactly) {
    for (const double quality : {0.0, 1.0, 2.0})
        for (const double hz : {110.0, 440.0, 2500.0})
            for (const double semitones : {-12.0, -5.0, 1.0, 7.0, 12.0}) {
                Rig rig(pitch::info());
                rig.set("quality", quality);
                rig.set("voice1_semitones", semitones);
                rig.start();
                Stereo audio = sine(80000, hz, 0.5f);
                for (float& v : audio.right) v *= 0.25f;
                rig.run(audio);
                const double wanted = hz * std::exp2(semitones / 12.0);
                CHECK_NEAR(toneDb(audio.left, wanted, 48000.0, 24000), -6.02, 0.1);
                CHECK_NEAR(toneDb(audio.right, wanted, 48000.0, 24000), -18.06, 0.1);  // Stays where it was.
                const FftBands bands({audio.left.begin() + 24000, audio.left.end()});
                const double rest = std::max(bands.bandDb(0.0, wanted - 25.0), bands.bandDb(wanted + 25.0, 24000.0));
                CHECK(rest - bands.bandDb(wanted - 25.0, wanted + 25.0) < -40.0);
            }
}

TEST(pitch_keeps_formants_in_place) {
    // A buzz with a resonance at 1 kHz, like a vowel, moved up by a fifth.
    Stereo vowel(96000);
    Svf filter;
    const SvfCoefficients resonance = SvfCoefficients::make(FilterType::Bell, 1000.0, 3.0, 24.0, 48000.0);
    for (size_t i = 0; i < vowel.size(); ++i) {
        const double phase = std::fmod(static_cast<double>(i) * 150.0 / 48000.0, 1.0);
        vowel.left[i] = vowel.right[i] = filter.process(resonance, 0.02f * static_cast<float>(1.0 - 2.0 * phase));
    }
    for (const double keep : {0.0, 1.0}) {
        Rig rig(pitch::info());
        rig.set("voice1_semitones", 7.0);
        rig.set("formants", keep);
        rig.start();
        Stereo audio = vowel;
        rig.run(audio);
        const FftBands bands({audio.left.begin() + 12000, audio.left.end()});
        const double oldPlace = bands.bandDb(900.0, 1125.0), newPlace = bands.bandDb(1350.0, 1690.0);
        CHECK(keep > 0.0 ? oldPlace > newPlace + 3.0 : newPlace > oldPlace + 3.0);
    }
}

namespace {
void service(Rig& rig) {
    if (rig.processor->wantsMainThread()) rig.processor->runOnMainThread();
}
void learnNoise(Rig& rig, Stereo sound) {
    rig.set("learn", 1.0);
    rig.run(sound);
    rig.set("learn", 0.0);
    Stereo pause(8192);
    rig.run(pause);
    service(rig);
    rig.run(pause);
    service(rig);
}
}  // namespace

TEST(spectral_removes_noise_and_leaves_the_rest) {
    for (const double job : {0.0, 1.0}) {
        Rig rig(spectral::info());
        rig.set("job", job);
        rig.set("reduction", 12.0);
        rig.start();
        if (job == 0.0) {
            Stereo before = noise(48000, 0.02f, 2);
            rig.run(before);
            CHECK_NEAR(rmsDb(before.left, 24000), -38.8, 0.3);  // Nothing learned, nothing removed.
            learnNoise(rig, noise(48000, 0.02f, 3));
        }
        Stereo hiss = noise(48000 * 4, 0.02f, 9);
        rig.run(hiss);
        CHECK_NEAR(rmsDb(hiss.left, 96000), -38.8 - 12.0, 0.7);
        // A note comes through at its full level, half a second of it at least.
        Stereo note = noise(30000, 0.02f, 11);
        const Stereo tone = sine(30000, 1000.0, 0.25f);
        for (size_t i = 0; i < note.size(); ++i) {
            note.left[i] += tone.left[i];
            note.right[i] += tone.right[i];
        }
        rig.run(note);
        CHECK_NEAR(toneDb(note.left, 1000.0, 48000.0, 6000), -12.04, 0.2);
    }
}

TEST(spectral_remembers_the_noise_with_the_session) {
    Rig first(spectral::info());
    first.start();
    learnNoise(first, noise(48000, 0.02f, 3));
    Rig second(spectral::info(), 44100.0);  // Even at another sample rate.
    CHECK(second.params.deserialize(first.params.serialize()));
    second.set("quality", 2.0);
    second.start();
    Stereo hiss = noise(96000, 0.02f, 9);
    second.run(hiss);
    CHECK_NEAR(rmsDb(hiss.left, 48000), -38.8 - 12.0, 0.7);
    for (const char* broken : {"", ":", "48000:", "abc:def", "99999999:!!!!", "0:!!!", "48000:!", "48000:~~~~~~"}) {
        second.params.setText("noise", broken);
        service(second);
        Stereo audio = noise(20000, 0.3f);
        second.run(audio);
        CHECK(allFinite(audio));
    }
}

TEST(spectral_tames_resonances_only) {
    const Stereo clean = programme(48000 * 4, -24.0, 2.0, 6.0);
    Stereo ringing = clean;
    Svf filter;
    const SvfCoefficients peak = SvfCoefficients::make(FilterType::Bell, 1000.0, 30.0, 24.0, 48000.0);
    for (size_t i = 0; i < ringing.size(); ++i)
        ringing.left[i] = ringing.right[i] = filter.process(peak, ringing.left[i]);
    Rig rig(spectral::info());
    rig.set("job", 2.0);
    rig.set("reduction", 20.0);
    rig.start();
    Stereo tamed = ringing;
    rig.run(tamed);
    const FftBands before(ringing.left), after(tamed.left);
    CHECK(after.bandDb(980.0, 1020.0) < before.bandDb(980.0, 1020.0) - 6.0);
    for (const double hz : {100.0, 300.0, 3000.0, 8000.0}) CHECK_NEAR(after.octaveDb(hz), before.octaveDb(hz), 0.5);
}

TEST(tune_reads_and_corrects) {
    // A buzzing voice, 35 cents flat of A3.
    const double sung = 220.0 * std::exp2(-0.35 / 12.0);
    Stereo voice(48000 * 2);
    for (size_t i = 0; i < voice.size(); ++i) {
        const double t = static_cast<double>(i) / 48000.0;
        for (int h = 1; h <= 8; ++h) voice.left[i] += static_cast<float>(0.2 / h * std::sin(2.0 * kPi * sung * h * t));
        voice.right[i] = voice.left[i];
    }
    for (const double range : {0.0, 1.0, 2.0}) {
        Rig tuner(tune::info());
        tuner.set("range", range);
        tuner.start();
        Stereo audio = voice;
        tuner.run(audio);
        CHECK(audio.left == voice.left);  // As a tuner, it changes nothing.
        CHECK_NEAR(tuner.telemetry.meter(0), 57.0 - 0.35, 0.01);

        Rig rig(tune::info());
        rig.set("correct", 1.0);
        rig.set("range", range);
        rig.start();
        audio = voice;
        rig.run(audio);
        const FftBands bands({audio.left.begin() + 48000, audio.left.end()});
        CHECK_NEAR(toneHz(audio.left, 60000), 220.0, 0.3);
        CHECK(bands.bandDb(230.0, 430.0) < bands.bandDb(210.0, 230.0) - 40.0);  // Clean between the harmonics.
    }
    // In C major, that A flat-ish note belongs to A. In a scale without A it moves to the nearest note there is.
    Rig rig(tune::info());
    rig.set("correct", 1.0);
    rig.set("scale", 10.0);  // Minor pentatonic
    rig.set("root", 1.0);    // of C#: C# E F# G# B
    rig.set("speed", 0.0);
    rig.start();
    Stereo audio = voice;
    rig.run(audio);
    CHECK_NEAR(toneHz(audio.left, 60000), 440.0 * std::exp2(-13.0 / 12.0), 0.5);  // G#3
}

TEST(vocoder_plays_notes_with_the_spectrum_of_the_voice) {
    // The "voice" is one band of noise around 1 kHz.
    Stereo voice = noise(96000, 0.8f);
    Svf filters[4];
    const SvfCoefficients band = SvfCoefficients::make(FilterType::BandPass, 1000.0, 5.0, 0.0, 48000.0);
    for (size_t i = 0; i < voice.size(); ++i)
        voice.left[i] = voice.right[i] = filters[1].process(band, filters[0].process(band, voice.left[i]));
    Rig rig(vocoder::info());
    rig.set("consonants", 0.0);
    rig.start();
    rig.processor->noteOn(57, 1.0f);
    Stereo audio = voice;
    rig.run(audio);
    const FftBands bands({audio.left.begin() + 24000, audio.left.end()});
    CHECK(bands.octaveDb(1000.0) > bands.octaveDb(250.0) + 20.0);
    CHECK(bands.octaveDb(1000.0) > bands.octaveDb(4000.0) + 20.0);
    // Its fifth harmonic is loud, and there is little halfway to the next one.
    CHECK(bands.bandDb(1085.0, 1115.0) > bands.bandDb(1195.0, 1225.0) + 15.0);
    CHECK_NEAR(rmsDb(audio.left, 24000), rmsDb(voice.left, 24000), 6.0);

    Rig silent(vocoder::info());
    silent.start();
    Stereo nothing(48000);
    const Stereo carrier = noise(48000, 0.5f);
    silent.set("source", 2.0);
    silent.run(nothing, 256, &carrier);
    CHECK(peak(nothing.left) == 0.0f);
}

namespace {
// A recording on disk that goes away with the test.
class TemporaryWave {
public:
    explicit TemporaryWave(const Stereo& sound, uint32_t rate = 48000)
        : path_((std::filesystem::temp_directory_path() /
                 ("beleth-test-" + std::to_string(std::random_device()()) + ".wav"))
                    .string()) {
        std::ofstream file(path_, std::ios::binary);
        const auto number = [&file](uint32_t value, int bytes) {
            for (int i = 0; i < bytes; ++i) file.put(static_cast<char>(value >> (8 * i)));
        };
        const auto bytes = static_cast<uint32_t>(sound.size() * 8);
        file << "RIFF";
        number(36 + bytes, 4);
        file << "WAVEfmt ";
        for (const auto& [value, size] :
             {std::pair{16u, 4}, {3u, 2}, {2u, 2}, {rate, 4}, {rate * 8, 4}, {8u, 2}, {32u, 2}})
            number(value, size);
        file << "data";
        number(bytes, 4);
        for (size_t i = 0; i < sound.size(); ++i)
            for (const float v : {sound.left[i], sound.right[i]}) file.write(reinterpret_cast<const char*>(&v), 4);
    }
    ~TemporaryWave() { std::filesystem::remove(path_); }
    TemporaryWave(const TemporaryWave&) = delete;
    TemporaryWave& operator=(const TemporaryWave&) = delete;

    // A sampler that plays it at full level.
    std::unique_ptr<Rig> sampler(std::initializer_list<std::pair<const char*, double>> settings = {}) const {
        auto rig = std::make_unique<Rig>(sampler::info());
        rig->params.setText("sample_file", path_);
        rig->set("sound", 0.0);
        rig->set("volume", 0.0);
        for (const auto& [key, value] : settings) rig->set(key, value);
        rig->start();
        return rig;
    }

private:
    std::string path_;
};

Stereo listen(Rig& rig, double seconds) {
    Stereo audio(static_cast<size_t>(seconds * rig.rate));
    rig.run(audio);
    return audio;
}

// Everything except one tone, in dB below it.
double impurityDb(const std::vector<float>& x, double hz, double rate = 48000.0) {
    const double tone = toneDb(x, hz, rate);
    std::vector<float> rest = x;
    double re = 0.0, im = 0.0;
    const auto turn = [&](size_t i) { return 2.0 * kPi * hz * static_cast<double>(i) / rate; };
    const auto whole = static_cast<size_t>(std::floor(static_cast<double>(x.size()) * hz / rate) * rate / hz);
    for (size_t i = 0; i < whole; ++i) {
        re += static_cast<double>(x[i]) * std::cos(turn(i));
        im += static_cast<double>(x[i]) * std::sin(turn(i));
    }
    for (size_t i = 0; i < x.size(); ++i)
        rest[i] -=
            static_cast<float>(2.0 / static_cast<double>(whole) * (re * std::cos(turn(i)) + im * std::sin(turn(i))));
    return rmsDb(rest) + 3.01 - tone;
}
}  // namespace

TEST(sampler_plays_in_tune_and_clean) {
    // Middle C, recorded at another sample rate. The root key is found without help.
    const double middleC = 440.0 * std::exp2(-9.0 / 12.0);
    const TemporaryWave wave(sine(44100 * 4, middleC, 0.5f, 44100.0), 44100);
    for (const int key : {36, 60, 61, 69, 84, 96}) {
        const auto rig = wave.sampler();
        rig->processor->noteOn(key, 1.0f);
        listen(*rig, 0.02);
        const Stereo audio = listen(*rig, 0.4);
        const double hz = 440.0 * std::exp2((key - 69.0) / 12.0);
        CHECK_NEAR(toneDb(audio.left, hz, 48000.0), -6.02, 0.05);
        CHECK(impurityDb(audio.left, hz) < -75.0);
    }
    // Following the keys can be turned off, and the wheel and the tuning still work.
    const auto rig = wave.sampler({{"follow", 0.0}, {"transpose", 7.0}, {"tune", 50.0}});
    rig->processor->pitchBend(-1.5f);
    rig->processor->noteOn(90, 1.0f);
    CHECK_NEAR(1200.0 * std::log2(toneHz(listen(*rig, 0.2).left, 1000) / middleC), 600.0, 0.5);
}

TEST(sampler_has_no_aliasing) {
    // 15 kHz, two octaves up, is beyond hearing. Nothing may come back down.
    const TemporaryWave wave(sine(48000 * 4, 15000.0, 0.5f));
    for (const auto& [key, wanted] : {std::pair{67, 0.0}, {72, -55.0}, {79, -75.0}, {84, -75.0}, {96, -75.0}}) {
        const auto rig = wave.sampler({{"root", 60.0}});
        rig->processor->noteOn(key, 1.0f);
        listen(*rig, 0.02);
        const double level = rmsDb(listen(*rig, 0.1).left) + 9.03;
        if (key == 67) {  // 22.5 kHz still fits, and may be softer.
            CHECK(level < 0.1);
            continue;
        }
        if (level > wanted) std::printf("  key %d: %.1f dB\n", key, level);
        CHECK(level < wanted);
    }
}

TEST(sampler_sounds_are_in_tune) {
    const std::vector<std::string>& sounds = sampler::info().params[0].choices;
    CHECK(sounds.size() >= 7);
    for (size_t sound = 1; sound < sounds.size(); ++sound) {
        Rig rig(sampler::info());
        rig.set("sound", static_cast<double>(sound));
        rig.start();
        rig.processor->noteOn(69, 1.0f);
        listen(rig, 0.1);
        const Stereo audio = listen(rig, 1.0);
        // The strongest frequency around A4, by looking closer and closer.
        double best = 440.0;
        for (double reach = 40.0; reach > 0.5; reach *= 0.25) {
            const double middle = best;
            double loudest = -200.0;
            for (int look = -8; look <= 8; ++look) {
                const double cents = 1200.0 * std::log2(middle / 440.0) + reach * look / 8.0;
                const double hz = 440.0 * std::exp2(cents / 1200.0), db = toneDb(audio.left, hz, 48000.0);
                if (db <= loudest) continue;
                loudest = db;
                best = hz;
            }
        }
        const double cents = 1200.0 * std::log2(best / 440.0);
        if (std::fabs(cents) > 4.0) std::printf("  %s: %.1f cents\n", sounds[sound].c_str(), cents);
        CHECK(std::fabs(cents) < 4.0);
    }
}

TEST(sampler_loops_without_a_seam) {
    // A steady tone, with a loop that does not fit its period: the plugin finds a point that does.
    const TemporaryWave tone(sine(48000, 441.7, 0.5f));
    const auto rig =
        tone.sampler({{"root", 60.0}, {"loop", 1.0}, {"loop_start", 41.3}, {"end", 83.7}, {"loop_fade", 20.0}});
    rig->processor->noteOn(60, 1.0f);
    const Stereo audio = listen(*rig, 8.0);
    float quietest = 1.0f, loudest = 0.0f;
    for (size_t at = 480; at + 480 <= audio.size(); at += 480) {
        quietest = std::min(quietest, peak(audio.left, at, at + 480));
        loudest = std::max(loudest, peak(audio.left, at, at + 480));
    }
    CHECK(quietest > 0.48f && loudest < 0.51f);

    // Noise is never alike, so a plain fade would dip by 3 dB in the middle.
    const TemporaryWave hiss(noise(48000 * 2, 0.5f));
    const auto second = hiss.sampler({{"root", 60.0}, {"loop", 1.0}, {"loop_start", 50.0}, {"loop_fade", 900.0}});
    second->processor->noteOn(60, 1.0f);
    listen(*second, 0.9);
    const double wanted = rmsDb(noise(48000, 0.5f).left);
    for (int part = 0; part < 20; ++part) CHECK_NEAR(rmsDb(listen(*second, 0.25).left), wanted, 0.5);
}

TEST(sampler_loop_can_move_while_playing) {
    const TemporaryWave tone(sine(48000 * 2, 200.0, 0.5f));
    const auto rig = tone.sampler({{"root", 60.0}, {"loop", 1.0}, {"loop_start", 50.0}, {"loop_fade", 20.0}});
    rig->processor->noteOn(60, 1.0f);
    Stereo audio = listen(*rig, 1.8);
    float jump = 0.0f, before = audio.left.back();
    for (const auto& [key, value] : {std::pair{"end", 60.0},
                                     {"loop_start", 20.0},
                                     {"end", 30.0},
                                     {"loop_fade", 200.0},
                                     {"end", 90.0},
                                     {"loop", 0.0}}) {
        rig->set(key, value);
        for (int i = 0; i < 2; ++i) service(*rig);
        audio = listen(*rig, 0.1);
        for (const float v : audio.left) {
            jump = std::max(jump, std::fabs(v - before));
            before = v;
        }
        CHECK(peak(audio.left) > 0.45f);
    }
    CHECK(jump < 0.02f);  // The tone itself moves by 0.013 per sample.
}

TEST(sampler_voices_and_keys) {
    const TemporaryWave tone(sine(48000 * 2, 441.0, 0.25f));
    // Three notes at once, then one voice only.
    for (const auto& [voices, wanted] : {std::pair{16.0, 0.75f}, {1.0, 0.25f}}) {
        const auto rig = tone.sampler({{"follow", 0.0}, {"voices", voices}});
        for (const int key : {40, 50, 60}) rig->processor->noteOn(key, 1.0f);
        listen(*rig, 0.05);
        CHECK_NEAR(peak(listen(*rig, 0.05).left), wanted, 0.01);
    }
    // Outside the range nothing sounds, whichever way round the ends are.
    const auto ranged = tone.sampler({{"low_key", 72.0}, {"high_key", 48.0}});
    ranged->processor->noteOn(47, 1.0f);
    ranged->processor->noteOn(73, 1.0f);
    CHECK(peak(listen(*ranged, 0.05).left) == 0.0f);
    ranged->processor->noteOn(60, 1.0f);
    CHECK(peak(listen(*ranged, 0.05).left) > 0.2f);
    // Letting go ends a note, unless it plays to the end. Stopping the song always does.
    for (const bool whole : {false, true}) {
        const auto rig = tone.sampler({{"whole", whole ? 1.0 : 0.0}, {"root", 60.0}, {"release", 20.0}});
        rig->processor->noteOn(60, 1.0f);
        rig->processor->noteOff(60);
        listen(*rig, 0.1);
        CHECK((peak(listen(*rig, 0.1).left) > 0.2f) == whole);
        rig->processor->noteOff(-1);
        listen(*rig, 0.1);
        CHECK(peak(listen(*rig, 0.1).left) == 0.0f);
    }
    // Half velocity is 12 dB softer, or not at all.
    for (const auto& [amount, wanted] : {std::pair{100.0, 0.0625f}, {0.0, 0.25f}}) {
        const auto rig = tone.sampler({{"velocity", amount}});
        rig->processor->noteOn(69, 0.5f);
        CHECK_NEAR(peak(listen(*rig, 0.1).left), wanted, 0.005);
    }
}

TEST(drums_play_on_the_general_midi_keys) {
    for (int key = 0; key < 128; ++key) {
        Rig rig(drums::info());
        rig.start();
        rig.processor->noteOn(key, 1.0f);
        rig.processor->noteOff(key);
        const bool sounds = peak(listen(rig, 0.1).left) > 0.05f;
        const bool wanted = (key >= 35 && key <= 52 && key != 37) || key == 55 || key == 57 || key == 59;
        CHECK(sounds == wanted);
    }
    // Clicking a pad in the window does the same.
    Rig rig(drums::info());
    rig.start();
    rig.telemetry.pressKey(36);
    CHECK(peak(listen(rig, 0.1).left) > 0.2f);
    CHECK(!rig.telemetry.takePressed(36));
}

TEST(drums_kick_follows_its_settings) {
    Rig rig(drums::info());
    for (const auto& [key, value] : {std::pair{"kick_pitch", 60.0},
                                     {"kick_sweep", 24.0},
                                     {"kick_sweep_time", 50.0},
                                     {"kick_decay", 1000.0},
                                     {"kick_click", 0.0},
                                     {"kick_drive", 0.0}})
        rig.set(key, value);
    rig.start();
    rig.processor->noteOn(36, 1.0f);
    const Stereo audio = listen(rig, 2.5);
    // Adding up the fall from two octaves above gives this average between the first five zero crossings...
    CHECK_NEAR(toneHz(audio.left, 10), 72.23, 0.1);
    CHECK_NEAR(toneHz(audio.left, 9600), 60.0, 0.1);
    // ...and 40 dB softer after the time shown.
    CHECK_NEAR(rmsDb(audio.left, 48000 + 9600, 48000 + 14400) - rmsDb(audio.left, 9600, 14400), -40.0, 0.5);
    CHECK(peak(audio.left, 48000 * 2 + 4800) == 0.0f);
}

TEST(drums_levels_fit_together) {
    for (size_t preset = 0; preset <= drums::info().presets.size(); ++preset)
        for (const int key : {36, 38, 39, 42, 46, 41, 45, 50, 49}) {
            Rig rig(drums::info());
            if (preset > 0) rig.load(drums::info().presets[preset - 1].name);
            rig.start();
            rig.processor->noteOn(key, 1.0f);
            const Stereo audio = listen(rig, 1.0);
            const float loudest = std::max(peak(audio.left), peak(audio.right));
            if (loudest < 0.2f || loudest > 1.0f)
                std::printf("  preset %zu, key %d: %.2f\n", preset, key, static_cast<double>(loudest));
            CHECK(loudest >= 0.2f && loudest <= 1.0f);
        }
}

TEST(drums_hats_and_rolls) {
    // Closing the hat stops the open one, but nothing else does.
    for (const auto& [key, stops] : {std::pair{42, true}, {44, true}, {36, false}}) {
        Rig rig(drums::info());
        rig.set("hat_open", 3000.0);
        rig.set("hat_closed", 10.0);
        rig.set("kick_level", -60.0);
        rig.start();
        rig.processor->noteOn(46, 1.0f);
        listen(rig, 0.1);
        rig.processor->noteOn(key, 1.0f);
        listen(rig, 0.1);
        CHECK((peak(listen(rig, 0.1).left) < 0.001f) == stops);
    }
    // A fast roll on a long kick has no clicks.
    Rig rig(drums::info());
    for (const auto& [key, value] :
         {std::pair{"kick_decay", 4000.0}, {"kick_click", 0.0}, {"kick_drive", 0.0}, {"kick_sweep", 0.0}})
        rig.set(key, value);
    rig.start();
    float jump = 0.0f, before = 0.0f;
    for (int hit = 0; hit < 20; ++hit) {
        rig.processor->noteOn(36, 1.0f);
        for (const float v : listen(rig, 0.043).left) {
            jump = std::max(jump, std::fabs(v - before));
            before = v;
        }
    }
    CHECK(jump < 0.02f);
}

namespace {
// A drum pattern from the synthesiser: key, time in seconds and velocity of each hit.
struct Strike {
    int key;
    double time;
    float velocity;
};
Stereo pattern(std::vector<Strike> strikes, double seconds, const char* kit = "Acoustic-like") {
    Rig rig(drums::info());
    rig.load(kit);
    rig.start();
    std::vector<Rig::Moment> events;
    for (const Strike& s : strikes)
        events.push_back({static_cast<int64_t>(s.time * 48000.0),
                          MidiMessage::noteOn(0, s.key, static_cast<int>(s.velocity * 127.0f))});
    std::sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    Stereo result(static_cast<size_t>(seconds * 48000.0));
    size_t at = 0;
    for (const Rig::Moment& e : events) {
        Stereo part(static_cast<size_t>(e.time) - at);
        rig.run(part);
        std::copy(part.left.begin(), part.left.end(), result.left.begin() + static_cast<std::ptrdiff_t>(at));
        at = static_cast<size_t>(e.time);
        rig.processor->midi(e.message);
    }
    Stereo part(result.size() - at);
    rig.run(part);
    std::copy(part.left.begin(), part.left.end(), result.left.begin() + static_cast<std::ptrdiff_t>(at));
    result.right = result.left;
    return result;
}
std::vector<Rig::Moment> notesFrom(Rig& rig, Stereo audio, uint32_t blockSize = 256) {
    std::vector<Rig::Moment> notes;
    for (size_t at = 0; at < audio.size(); at += blockSize) {
        Stereo part(std::min<size_t>(blockSize, audio.size() - at));
        std::copy_n(audio.left.begin() + static_cast<std::ptrdiff_t>(at), part.size(), part.left.begin());
        std::copy_n(audio.right.begin() + static_cast<std::ptrdiff_t>(at), part.size(), part.right.begin());
        rig.run(part, blockSize);
        for (const MidiOut::Event& e : rig.midiOut) notes.push_back({static_cast<int64_t>(at) + e.frame, e.message});
    }
    return notes;
}
}  // namespace

TEST(trigger_finds_every_hit_once) {
    // Two bars at 120 with kick, snare, hats on every eighth, and quiet kicks in between.
    std::vector<Strike> all;
    std::vector<double> kicks, snares, hats;
    for (int step = 0; step < 32; ++step) {
        const double time = 0.05 + step * 0.125;
        if (step % 8 == 0 || step % 8 == 6 || step == 15) all.push_back({36, time, 0.9f}), kicks.push_back(time);
        if (step % 8 == 4) all.push_back({38, time, 0.9f}), snares.push_back(time);
        if (step % 2 == 0) all.push_back({42, time, 0.9f}), hats.push_back(time);
    }
    const Stereo audio = pattern(all, 4.2);
    for (const auto& [preset, key, wanted] : {std::tuple{"Kick", 36, kicks}, {"Snare", 38, snares}}) {
        Rig rig(trigger::info());
        rig.load(preset);
        // In the range of the snare (-7 to -10 dB) this kick clicks at -14 dB and below. The threshold goes in between.
        if (key == 38) rig.set("threshold", -12.0);
        rig.start();
        std::vector<double> found;
        for (const Rig::Moment& m : notesFrom(rig, audio))
            if (m.message.isNoteOn()) {
                CHECK(m.message.data1 == key);
                found.push_back(static_cast<double>(m.time) / 48000.0);
            }
        if (found.size() != wanted.size())
            std::printf("  %s: %zu notes instead of %zu\n", preset, found.size(), wanted.size());
        CHECK(found.size() == wanted.size());
        for (size_t i = 0; i < std::min(found.size(), wanted.size()); ++i)
            CHECK(found[i] >= wanted[i] && found[i] < wanted[i] + 0.012);
    }
    // Alone, hats are found up to sixteenths at 180.
    std::vector<Strike> fast;
    for (int step = 0; step < 24; ++step) fast.push_back({42, 0.05 + step * 0.0833, step % 2 == 0 ? 1.0f : 0.7f});
    Rig rig(trigger::info());
    rig.load("Hi-hat");
    rig.start();
    int on = 0;
    for (const Rig::Moment& m : notesFrom(rig, pattern(fast, 2.2))) on += m.message.isNoteOn() ? 1 : 0;
    if (on != 24) std::printf("  %d hats\n", on);
    CHECK(on == 24);
}

TEST(trigger_times_and_velocities_are_exact) {
    // Bursts that start at once: the note comes after the time to find the peak, and ends after its length.
    const auto burst = [](double db) {
        Stereo s(48000);
        const Stereo tone = sine(4800, 1000.0, dbToGain(static_cast<float>(db)));
        std::copy(tone.left.begin(), tone.left.end(), s.left.begin() + 1000);
        return s;
    };
    for (const auto& [db, velocity] : {std::pair{-3.0, 127}, {0.0, 127}, {-13.5, 79}, {-23.5, 32}, {-25.0, 0}})
        for (const uint32_t blockSize : {64u, 500u}) {
            Rig rig(trigger::info());
            rig.set("channel", 3.0);
            rig.start();
            const auto notes = notesFrom(rig, burst(db), blockSize);
            CHECK(notes.size() == (velocity > 0 ? 2u : 0u));
            if (notes.size() != 2) continue;
            CHECK(notes[0].message.isNoteOn() && notes[0].message.channel() == 2 && notes[0].message.data1 == 60);
            CHECK_NEAR(notes[0].message.data2, velocity, 1.0);
            CHECK(notes[0].time >= 1096 && notes[0].time < 1096 + 13);  // Within a quarter wave of 1 kHz.
            CHECK(notes[1].message.isNoteOff() && notes[1].time - notes[0].time == 4800);
        }
    // A steady sound is one hit, however long and loud. Silence and the audio path stay as they are.
    Rig rig(trigger::info());
    rig.start();
    const Stereo steady = programme(48000 * 4, -12.0, 0.01, 0.0);
    int on = 0;
    for (const Rig::Moment& m : notesFrom(rig, steady)) on += m.message.isNoteOn() ? 1 : 0;
    if (on != 1) std::printf("  %d notes from steady noise\n", on);
    CHECK(on == 1);
    Rig clean(trigger::info());
    clean.start();
    Stereo copy = steady;
    clean.run(copy);
    CHECK(copy.left == steady.left);
}

namespace {
// What each speaker of a layout gets from a mono sound of level 1.
std::vector<float> speakerLevels(size_t layout, std::initializer_list<std::pair<const char*, double>> settings) {
    Rig rig(surround::info());
    rig.telemetry.setOutputLayout(layout);
    for (const auto& [key, value] : settings) rig.set(key, value);
    rig.start();
    rig.wholeOutputs = true;
    Stereo audio(64);
    std::fill(audio.left.begin(), audio.left.end(), 1.0f);  // The left side carries it.
    rig.run(audio, 64);
    std::vector<float> levels = {audio.left[63], audio.right[63]};
    for (size_t s = 2; s < surround::info().outputLayouts[layout].speakers.size(); ++s)
        levels.push_back(rig.more[s][63]);
    return levels;
}
}  // namespace

TEST(surround_is_transparent_by_default) {
    const Stereo source = noise(4800, 0.5f);
    for (const size_t layout : {0u, 2u, 3u, 4u}) {
        Rig rig(surround::info());
        rig.telemetry.setOutputLayout(layout);
        rig.start();
        rig.wholeOutputs = true;
        Stereo audio = source;
        rig.run(audio);
        double worst = 0.0;
        for (size_t i = 0; i < audio.size(); ++i)
            worst = std::max({worst, std::fabs(static_cast<double>(audio.left[i] - source.left[i])),
                              std::fabs(static_cast<double>(audio.right[i] - source.right[i]))});
        CHECK(worst < 1e-6);
        for (size_t s = 2; s < surround::info().outputLayouts[layout].speakers.size(); ++s)
            CHECK(peak(rig.more[s]) < 1e-6f);
    }
}

TEST(surround_points_where_it_says) {
    // Straight at a speaker, only that one plays. Order: L R C LFE Lb Rb Ls Rs, then the four above.
    for (const auto& [direction, speaker] :
         {std::pair{-30.0, 0u}, {30.0, 1u}, {0.0, 2u}, {-135.0, 4u}, {135.0, 5u}, {-90.0, 6u}, {90.0, 7u}}) {
        const auto levels = speakerLevels(4, {{"width", 0.0}, {"direction", direction}});
        for (size_t s = 0; s < levels.size(); ++s) CHECK_NEAR(levels[s], s == speaker ? 1.0 : 0.0, 1e-3);
    }
    // Above, the corners are at 45 degrees.
    const auto high = speakerLevels(4, {{"width", 0.0}, {"direction", 135.0}, {"height", 100.0}});
    for (size_t s = 0; s < high.size(); ++s) CHECK_NEAR(high[s], s == 11 ? 1.0 : 0.0, 1e-3);
    // The two gains between two speakers follow the sine law of vector base panning.
    const auto between = speakerLevels(2, {{"width", 0.0}, {"direction", 50.0}});
    CHECK_NEAR(between[1] / between[5], std::sin(kPi / 3.0) / std::sin(kPi / 9.0), 1e-3);
    // Without the centre speaker, a sound in the middle comes from both sides of it.
    const auto split = speakerLevels(2, {{"width", 0.0}, {"centre", 0.0}});
    CHECK_NEAR(split[0], std::sqrt(0.5), 1e-3);
    CHECK_NEAR(split[1], std::sqrt(0.5), 1e-3);
    CHECK(split[2] == 0.0f);
}

TEST(surround_is_equally_loud_everywhere) {
    for (size_t layout = 0; layout < surround::info().outputLayouts.size(); ++layout)
        for (int direction = -180; direction <= 180; direction += 15)
            for (const double distance : {0.0, 60.0, 100.0})
                for (const double height : {0.0, 40.0}) {
                    double power = 0.0;
                    for (const float level : speakerLevels(
                             layout,
                             {{"direction", direction}, {"distance", distance}, {"height", height}, {"centre", 30.0}}))
                        power += static_cast<double>(level) * static_cast<double>(level);
                    CHECK_NEAR(power, 1.0, 1e-3);
                }
}

TEST(surround_turns_and_feeds_the_lfe) {
    // One turn in two seconds: after half a second the sound is a quarter turn further, on the right.
    Rig rig(surround::info());
    rig.telemetry.setOutputLayout(3);
    for (const auto& [key, value] : {std::pair{"width", 0.0}, {"spin", 0.5}, {"lfe", 0.0}}) rig.set(key, value);
    rig.start();
    rig.wholeOutputs = true;
    Stereo audio = sine(24000, 40.0, 0.5f);
    rig.run(audio);
    CHECK_NEAR(peak(rig.more[7], 22000, 24000), 1.0, 0.02);  // Both sides of the source, 0.5 each.
    CHECK(peak(audio.left, 22000) < 0.01f);
    // The LFE gets what is below 120 Hz, and nothing else.
    CHECK_NEAR(gainToDb(peak(rig.more[3], 12000, 24000) / 0.5f), 0.0, 0.2);
    rig.start();
    Stereo high = sine(24000, 1000.0, 0.5f);
    rig.run(high);
    CHECK(gainToDb(peak(rig.more[3], 12000, 24000) / 0.5f) < -70.0f);
}

namespace {
// Runs in real time, because the network thread does. After a delay it goes on from there: hurrying to catch up would
// leave the network no time to deliver, which no sound card does, and fail on busy computers.
class Pace {
public:
    explicit Pace(double seconds) : step_(seconds) {}
    void wait() {
        const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(step_);
        next_ = std::max(next_ + step, std::chrono::steady_clock::now() + step / 2);
        std::this_thread::sleep_until(next_);
    }

private:
    std::chrono::duration<double> step_;
    std::chrono::steady_clock::time_point next_ = std::chrono::steady_clock::now();
};
// Quietest and loudest peak of 5 ms pieces.
std::pair<float, float> steadiness(const std::vector<float>& x, size_t from) {
    float quietest = 10.0f, loudest = 0.0f;
    for (size_t at = from; at + 240 <= x.size(); at += 240) {
        quietest = std::min(quietest, peak(x, at, at + 240));
        loudest = std::max(loudest, peak(x, at, at + 240));
    }
    return {quietest, loudest};
}
struct Carried {
    Stereo heard{0};
    bool senderHearsItself = true;
    float stranger = 0.0f, connected = 0.0f, waiting = 0.0f, lost = 0.0f, afterwards = 0.0f;
    bool clean() const {
        const auto [quietest, loudest] = steadiness(heard.left, 48000);
        return quietest > 0.49f && loudest < 0.51f && std::fabs(waiting - 80.0f) <= 25.0f && lost == 0.0f &&
               afterwards == 0.0f;
    }
};
// Two plugins, one at 44.1 kHz and one at 48 kHz, connected through this computer's loopback, and a third one on
// another channel. `slower` stretches time for all of them alike.
Carried carryTone(double slower) {
    Rig sender(network::info(), 44100.0), receiver(network::info(), 48000.0), stranger(network::info(), 48000.0);
    for (Rig* rig : {&sender, &receiver, &stranger}) rig->set("channel", 5.0);
    stranger.set("channel", 6.0);
    sender.set("mode", 1.0);
    for (Rig* rig : {&receiver, &stranger}) {
        rig->set("mode", 2.0);
        rig->set("keep", 0.0);
        rig->set("buffer", 80.0);
    }
    for (Rig* rig : {&sender, &receiver, &stranger}) rig->start();

    constexpr int kBlocks = 200;  // Of 10 ms.
    Carried result;
    result.heard = Stereo(480 * kBlocks);
    Pace pace(0.01 * slower);
    for (int block = 0; block < kBlocks; ++block) {
        Stereo tone(441);
        for (size_t i = 0; i < 441; ++i) {
            const double at = static_cast<double>(block * 441) + static_cast<double>(i);
            tone.left[i] = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 1000.0 * at / 44100.0));
            tone.right[i] = -0.5f * tone.left[i];
        }
        const Stereo before = tone;
        sender.run(tone, 441);
        result.senderHearsItself = result.senderHearsItself && tone.left == before.left;
        Stereo out(480), other(480);
        receiver.run(out, 480);
        stranger.run(other, 480);
        result.stranger = std::max(result.stranger, peak(other.left));
        std::copy(out.left.begin(), out.left.end(), result.heard.left.begin() + block * 480);
        std::copy(out.right.begin(), out.right.end(), result.heard.right.begin() + block * 480);
        pace.wait();
    }
    result.connected = sender.telemetry.meter(2);
    result.waiting = receiver.telemetry.meter(3);
    result.lost = receiver.telemetry.meter(5);

    // Once the sender is gone, the receiver falls silent by itself.
    sender.set("mode", 0.0);
    sender.processor->runOnMainThread();
    Stereo rest(48000);
    receiver.run(rest, 480);
    result.afterwards = peak(rest.left, 24000);
    return result;
}
}  // namespace

TEST(network_carries_a_clean_tone) {
    // A computer too busy for real time gets more of it. What is wrong at every speed is wrong with the plugin.
    Carried carried = carryTone(1.0);
    for (double slower = 2.0; !carried.clean() && slower <= 8.0; slower *= 2.0) {
        std::printf("  not clean, trying again %g times slower\n", slower);
        carried = carryTone(slower);
    }
    CHECK(carried.senderHearsItself);
    CHECK(carried.stranger == 0.0f);
    // Connected within a second, then without a gap, at the right pitch and level.
    const auto [quietest, loudest] = steadiness(carried.heard.left, 48000);
    CHECK(quietest > 0.49f && loudest < 0.51f);
    CHECK_NEAR(peak(carried.heard.right, 48000), 0.25, 0.005);
    CHECK_NEAR(toneHz(carried.heard.left, 60000), 1000.0, 2.0);  // The clocks are matched by up to 0.1 %.
    CHECK(carried.connected == 1.0f);
    CHECK_NEAR(carried.waiting, 80.0, 25.0);
    CHECK(carried.lost == 0.0f);
    CHECK(carried.afterwards == 0.0f);
}

TEST(network_survives_bad_packets) {
    // Plays the sender by hand: packets out of order, one missing, and plenty of rubbish.
    LinkPlace place;
    place.channel = 9;
    place.onlyThisComputer = true;
    UdpSocket socket;
    CHECK(socket.bind({kLoopback, place.port()}, false));
    LinkReceiver receiver(place);
    socket.wait(1000);
    char call[128] = {};
    NetAddress from;
    CHECK(socket.receive(call, sizeof(call) - 1, from) > 0);
    CHECK(std::string(call).starts_with("BELETH-LINK 1 ") && from.ip == kLoopback);

    const auto say = [&](const std::string& text) { CHECK(socket.send(from, text.data(), text.size())); };
    const std::string right = "v=0\r\na=rtpmap:97 L24/48000/2\r\na=ssrc:77\r\n";
    for (const char* wrong : {"v=", "v=0\r\na=rtpmap:97 L24/", "v=0\r\na=rtpmap:97 L24/5/2\r\na=ssrc:1\r\n", "x"})
        say(wrong);
    const auto packet = [&](uint16_t sequence, uint32_t time, uint32_t source, size_t frames, float value) {
        std::string p = {'\x80', 97};
        const auto number = [&p](uint32_t v, int bytes) {
            for (int b = bytes - 1; b >= 0; --b) p.push_back(static_cast<char>(v >> (8 * b)));
        };
        number(sequence, 2);
        number(time, 4);
        number(source, 4);
        for (size_t i = 0; i < 2 * frames; ++i)
            number(static_cast<uint32_t>(static_cast<int32_t>(value * 8388607.0f)), 3);
        say(p);
    };
    packet(1, 0, 77, 120, 0.9f);  // Too early: nobody has said what it is.
    say(right);
    Random random(3);
    for (int i = 0; i < 50; ++i) {
        std::string rubbish(1 + random() % 1400, ' ');
        for (char& c : rubbish) c = static_cast<char>(random());
        say(rubbish);
    }
    packet(5, 0, 78, 120, 0.9f);  // From somebody else.
    packet(5, 0, 77, 0, 0.9f);    // Empty.
    // Fifty packets that start close to where both counters wrap around. 20 and 21 swap places, 30 never comes.
    for (uint32_t i = 0; i < 50; ++i) {
        const uint32_t n = i == 20 ? 21 : i == 21 ? 20 : i;
        if (n != 30) packet(static_cast<uint16_t>(65530u + n), 0xFFFFFF00u + n * 120u, 77, 120, 0.25f);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Stereo out(6000);
    receiver.pull(out.left.data(), out.right.data(), 6000, 48000.0, 124.0);  // Nearly everything that came.
    CHECK(receiver.lostPackets() == 1 && receiver.senderRate() == 48000);
    size_t silent = 0;
    for (size_t i = 200; i < 5700; ++i) silent += std::fabs(out.left[i]) < 0.01f ? 1u : 0u;
    CHECK(silent > 80 && silent < 125);  // Only the one that never came.
    CHECK(peak(out.left) < 0.3f);
}

int main(int argc, char** argv) { return check::runAll(argc, argv); }
