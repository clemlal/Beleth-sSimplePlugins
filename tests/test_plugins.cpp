// SPDX-License-Identifier: MIT
#include <atomic>
#include <cstdlib>
#include <new>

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
void operator delete(void* p) noexcept {
    if (gCounting.load(std::memory_order_relaxed) && p != nullptr) ++gAllocations;
    std::free(p);
}
void operator delete(void* p, size_t) noexcept { operator delete(p); }

namespace {
void randomize(Rig& rig, std::mt19937& random) {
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
    std::mt19937 random(42);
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
            const double change = rmsDb(audio.left, 48000) - (plugin->instrument ? -18.0 : rmsDb(source.left, 48000));
            const bool good = allFinite(audio) && peak(audio.left) < 1.6f && change < 6.0 && change > -14.0;
            if (!good && !(plugin->instrument && preset.name == "Pluck"))
                std::printf("  %s, %s: %+.1f dB\n", plugin->name.c_str(), preset.name.c_str(), change);
            CHECK(good || (plugin->instrument && preset.name == "Pluck"));  // Has faded away by then.
        }
}

TEST(all_never_allocate_while_processing) {
    std::mt19937 random(7);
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
    for (const PluginInfo* plugin : allPlugins()) {
        if (plugin == &limiter::info()) continue;
        Rig rig(*plugin);
        CHECK(rig.processor->latency(48000.0) == 0);  // Zero latency unless the user asks for lookahead.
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
    std::mt19937 random(11);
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

int main(int argc, char** argv) { return check::runAll(argc, argv); }
