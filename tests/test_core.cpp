// SPDX-License-Identifier: MIT
#include "bsp/dsp/audio_file.hpp"
#include "bsp/dsp/convolver.hpp"
#include "bsp/dsp/dynamics.hpp"
#include "bsp/dsp/filters.hpp"
#include "bsp/gui/canvas.hpp"
#include "check.hpp"
#include "rig.hpp"

#include <filesystem>
#include <fstream>
#include <random>
#include <set>

using namespace bsp;
using namespace bsp::testing;

TEST(params_convert_both_ways) {
    for (const PluginInfo* plugin : allPlugins())
        for (const ParamInfo& p : plugin->params)
            for (const double t : {0.0, 0.13, 0.5, 0.77, 1.0}) {
                const double value = p.fromNormalized(t);
                CHECK(value >= p.min && value <= p.max);
                if (!p.isStepped()) CHECK_NEAR(p.toNormalized(value), t, 1e-9);
            }
}

TEST(params_text_reads_back) {
    for (const PluginInfo* plugin : allPlugins())
        for (const ParamInfo& p : plugin->params)
            for (int step = 0; step <= 2000; ++step) {
                const std::string text = p.format(p.fromNormalized(step / 2000.0));
                double parsed = 0.0;
                CHECK(p.parse(text, parsed));
                CHECK(p.format(parsed) == text);
            }
}

TEST(params_read_as_whole_numbers) {
    ParamStore store({integer(1, "n", "N", -24, 24, 0)});
    for (int n = -24; n <= 24; ++n) {
        store.set(1, n);
        CHECK(store.geti(1) == n);
    }
}

TEST(params_know_the_names_of_keys) {
    const ParamInfo p = keyNumber(1, "key", "Key", 60);
    CHECK(p.format(60.0) == "C4" && p.format(0.0) == "C-1" && p.format(127.0) == "G9");
    for (int key = 0; key < 128; ++key) {
        double value = -1.0;
        CHECK(p.parse(p.format(key), value) && value == key);
    }
    double value = 0.0;
    CHECK(p.parse("Bb3", value) && value == 58.0);
    CHECK(p.parse("61", value) && value == 61.0);
    CHECK(!p.parse("h2", value) && !p.parse("c", value));
}

TEST(params_ids_and_keys_are_unique) {
    std::set<std::string> plugins;
    for (const PluginInfo* plugin : allPlugins()) {
        CHECK(plugins.insert(plugin->id).second);
        std::set<uint32_t> ids;
        std::set<std::string> keys;
        for (const ParamInfo& p : plugin->params) {
            CHECK(ids.insert(p.id).second);
            CHECK(keys.insert(p.key).second);
            CHECK(p.key.find(' ') == std::string::npos);
            CHECK(p.def >= p.min && p.def <= p.max);
        }
    }
}

TEST(params_fit_in_live) {
    // Ableton Live shows every control in its device chain only up to this number.
    for (const PluginInfo* plugin : allPlugins()) CHECK(plugin->params.size() <= 64);
}

TEST(state_round_trip) {
    ParamStore a(eq::info().params), b(eq::info().params);
    std::mt19937 random(3);
    std::uniform_real_distribution<double> t(0.0, 1.0);
    for (const ParamInfo& p : a.infos()) a.set(p.id, p.fromNormalized(t(random)));
    a.setText("impulse_file", "/tmp/a folder/r\xC3\xA9verb.wav");
    CHECK(b.deserialize(a.serialize()));
    for (const ParamInfo& p : a.infos()) CHECK(a.get(p.id) == b.get(p.id));
    CHECK(b.text("impulse_file") == a.text("impulse_file"));
}

TEST(state_tolerates_other_versions_and_garbage) {
    ParamStore s(trim::info().params);
    CHECK(s.deserialize("beleth-state 1\nparam from_the_future 3\nparam gain -6\nwhat is this\nparam width banana\n"));
    CHECK_NEAR(s.get(1), -6.0, 0.0);
    CHECK_NEAR(s.get(3), 100.0, 0.0);
    CHECK(!s.deserialize("not ours"));
    CHECK(!s.deserialize(""));
    CHECK_NEAR(s.get(1), -6.0, 0.0);
    CHECK(s.deserialize("beleth-state 1\nparam gain 1e99\n"));
    CHECK_NEAR(s.get(1), 24.0, 0.0);
}

TEST(presets_are_complete_and_valid) {
    for (const PluginInfo* info : allPlugins()) {
        CHECK(!info->presets.empty());
        std::set<std::string> names = {"Default"};
        for (const Preset& preset : info->presets) {
            CHECK(names.insert(preset.name).second);
            CHECK(!preset.note.empty() && !preset.settings.empty());
            std::set<std::string> keys;
            for (const Setting& setting : preset.settings) {
                bool good = keys.insert(setting.key).second, found = false;
                for (const ParamInfo& p : info->params) {
                    double value = 0.0;
                    if (p.key != setting.key) continue;
                    found = true;
                    good = good && resolve(p, setting, value);
                }
                if (!good || !found)
                    std::printf("  %s, %s: %s\n", info->name.c_str(), preset.name.c_str(), setting.key.c_str());
                CHECK(good && found);
            }
        }
    }
}

TEST(texts_fit_in_the_window) {
    Canvas canvas;
    canvas.resize(800, 100, 2.0f);
    for (const PluginInfo* info : allPlugins()) {
        CHECK(canvas.textWidth(info->name, 12.5f, true) < (info->columns > 1 ? 280.0f : 126.0f));
        for (const ParamInfo& p : info->params) {
            const float box = (info->columns > 1 ? 201.0f : 260.0f) - 44.0f;
            bool fits = canvas.textWidth(p.name, 11.5f) < 93.0f;
            for (const std::string& c : p.choices) fits = fits && canvas.textWidth(c, 11.0f) <= box;
            for (const double v : {p.min, p.def, p.max})
                fits = fits && (!p.choices.empty() || canvas.textWidth(p.format(v), 11.0f) < 60.0f);
            if (!fits) std::printf("  %s: %s\n", info->name.c_str(), p.name.c_str());
            CHECK(fits);
        }
    }
    for (const PluginInfo* info : allPlugins())
        for (const Preset& preset : info->presets) {
            const float room = info->columns > 1 ? 376.0f : 332.0f;
            if (canvas.textWidth(preset.note, 10.0f) > room) std::printf("  too long: %s\n", preset.note.c_str());
            CHECK(canvas.textWidth(preset.note, 10.0f) <= room);
            CHECK(canvas.textWidth(preset.name + " *", 11.0f) <= (info->columns > 1 ? 206.0f : 134.0f));
        }
}

TEST(presets_can_be_saved_and_loaded) {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / ("beleth-test-" + std::to_string(std::random_device()()));
    ParamStore params(gate::info().params), other(eq::info().params);
    const uint32_t threshold = gate::info().params[0].id;
    PresetBank bank(gate::info(), params, (folder / "Gate").string());
    const size_t factory = bank.entries().size();
    CHECK(bank.current() == 0 && !bank.isModified());

    CHECK(bank.load(2));
    CHECK(bank.currentName() == bank.entries()[2].name && !bank.isModified());
    params.set(threshold, -13.5);
    CHECK(bank.isModified());

    CHECK(bank.prepareFolder());
    const std::string path = (folder / "Gate" / "My L'\xC3\xA9t\xC3\xA9 $(x)").string();
    CHECK(bank.save(path));
    CHECK(bank.entries().size() == factory + 1 && bank.current() == static_cast<int>(factory) && !bank.isModified());
    CHECK(bank.load(0));
    CHECK(params.get(threshold) == gate::info().params[0].def);
    CHECK(bank.step(-1));  // Wraps around to the user's preset.
    CHECK_NEAR(params.get(threshold), -13.5, 1e-9);
    CHECK(bank.step(1) && bank.current() == 0);

    // The session remembers the name, and still knows whether the sound was changed.
    CHECK(bank.load(factory));
    params.set(threshold, -20.0);
    ParamStore restored(gate::info().params);
    CHECK(restored.deserialize(params.serialize()));
    PresetBank again(gate::info(), restored, bank.folder());
    again.refresh();
    CHECK(again.current() == static_cast<int>(factory) && again.isModified());
    restored.set(threshold, -13.5);
    CHECK(!again.isModified());

    // A preset for one plugin must not load in another one.
    PresetBank wrong(eq::info(), other, bank.folder());
    wrong.refresh();
    const std::string before = other.serialize();
    CHECK(!wrong.load(wrong.entries().size() - 1) && other.serialize() == before);
    CHECK(!bank.save((folder / "missing" / "x").string()));

    std::ofstream(folder / "Gate" / "broken.belethpreset") << "nonsense";
    bank.refresh();
    CHECK(bank.entries().size() == factory + 2);
    for (size_t i = factory; i < bank.entries().size(); ++i)
        CHECK(bank.load(i) == (bank.entries()[i].name != "broken"));
    fs::remove_all(folder);
}

TEST(fft_matches_definition) {
    for (const uint32_t size : {4u, 8u, 64u, 512u}) {
        RealFft fft(size);
        const Stereo x = noise(size, 1.0f);
        std::vector<float> re(fft.bins()), im(fft.bins()), back(size);
        fft.forward(x.left.data(), re.data(), im.data());
        for (uint32_t k = 0; k < fft.bins(); ++k) {
            double sumRe = 0.0, sumIm = 0.0;
            for (uint32_t n = 0; n < size; ++n) {
                const double angle = -2.0 * kPi * k * n / size;
                sumRe += static_cast<double>(x.left[n]) * std::cos(angle);
                sumIm += static_cast<double>(x.left[n]) * std::sin(angle);
            }
            CHECK_NEAR(re[k], sumRe, 1e-3);
            CHECK_NEAR(im[k], sumIm, 1e-3);
        }
        fft.inverse(re.data(), im.data(), back.data());
        for (uint32_t n = 0; n < size; ++n) CHECK_NEAR(back[n], x.left[n], 1e-5);
    }
}

TEST(convolver_matches_direct_sum) {
    const Stereo input = noise(9000, 1.0f, 5);
    for (const size_t length : {1u, 63u, 64u, 65u, 511u, 513u, 4097u, 8300u}) {
        const std::vector<float> h = noise(length, 1.0f, 9).left;
        Convolver convolver(h);
        double worst = 0.0;
        for (size_t n = 0; n < input.size(); ++n) {
            const double actual = static_cast<double>(convolver.process(input.left[n]));
            if (n % 37 != 0 && n > 200) continue;
            double expected = 0.0;
            for (size_t k = 0; k <= std::min(n, length - 1); ++k)
                expected += static_cast<double>(h[k]) * static_cast<double>(input.left[n - k]);
            worst = std::max(worst, std::fabs(actual - expected));
        }
        CHECK_NEAR(worst, 0.0, 2e-3);
    }
}

TEST(filters_match_their_formula) {
    const double rate = 48000.0;
    for (const FilterType type : {FilterType::LowPass, FilterType::HighPass, FilterType::BandPass, FilterType::Bell,
                                  FilterType::LowShelf, FilterType::HighShelf, FilterType::AllPass}) {
        const SvfCoefficients c = SvfCoefficients::make(type, 1000.0, 0.9, 7.0, rate);
        for (const double hz : {100.0, 700.0, 1000.0, 3000.0, 12000.0}) {
            Svf filter;
            Stereo x = sine(24000, hz, 0.5f);
            for (float& v : x.left) v = filter.process(c, v);
            CHECK_NEAR(toneDb(x.left, hz, rate, 4800) + 6.0206, 20.0 * std::log10(c.magnitude(hz, rate)), 0.02);
        }
    }
    const auto gainAt = [&](FilterType t, double hz) {
        return 20.0 * std::log10(SvfCoefficients::make(t, 1000.0, kButterworthQ, 6.0, rate).magnitude(hz, rate));
    };
    CHECK_NEAR(gainAt(FilterType::Bell, 1000.0), 6.0, 1e-6);
    CHECK_NEAR(gainAt(FilterType::LowShelf, 5.0), 6.0, 0.01);
    CHECK_NEAR(gainAt(FilterType::HighShelf, 23900.0), 6.0, 0.01);
    CHECK_NEAR(gainAt(FilterType::LowPass, 1000.0), -3.01, 0.01);
}

TEST(compressor_curve) {
    CHECK_NEAR(compressorGainDb(-30.0f, -20.0f, 4.0f, 0.0f), 0.0, 1e-6);
    CHECK_NEAR(compressorGainDb(-8.0f, -20.0f, 4.0f, 0.0f), -9.0, 1e-5);
    CHECK_NEAR(compressorGainDb(-8.0f, -20.0f, 4.0f, 6.0f), -9.0, 1e-5);
    float previous = 0.0f;  // The knee joins both straight parts without a step.
    for (float db = -40.0f; db < 0.0f; db += 0.01f) {
        const float gain = compressorGainDb(db, -20.0f, 4.0f, 12.0f);
        CHECK(std::fabs(gain - previous) < 0.01f);
        previous = gain;
    }
}

TEST(resampler_keeps_tones) {
    for (const double from : {44100.0, 96000.0}) {
        AudioData in;
        in.sampleRate = from;
        in.channels = {sine(static_cast<size_t>(from / 2.0), 1000.0, 0.5f, from).left};
        const AudioData out = resample(in, 48000.0);
        CHECK_NEAR(out.frames(), 24000, 1);
        CHECK_NEAR(toneDb(out.channels[0], 1000.0, 48000.0), -6.02, 0.02);
    }
    AudioData high;  // 30 kHz cannot exist at 48 kHz and must not fold back to 18 kHz.
    high.sampleRate = 96000.0;
    high.channels = {sine(48000, 30000.0, 0.5f, 96000.0).left};
    CHECK(toneDb(resample(high, 48000.0).channels[0], 18000.0, 48000.0) < -80.0);
}

TEST(broken_audio_files_are_refused) {
    AudioData out;
    CHECK(!loadAudioMemory("RIFF", 4, out, 1.0));
    CHECK(!loadAudioMemory("fLaC\0\0\0\0", 8, out, 1.0));
    CHECK(!loadAudioFile("/does/not/exist.wav", out, 1.0));
    CHECK(!loadAudioFile("/", out, 1.0));
}

int main(int argc, char** argv) { return check::runAll(argc, argv); }
