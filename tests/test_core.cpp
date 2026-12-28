// SPDX-License-Identifier: MIT
#include "bsp/dsp/audio_file.hpp"
#include "bsp/dsp/convolver.hpp"
#include "bsp/dsp/dynamics.hpp"
#include "bsp/dsp/filters.hpp"
#include "check.hpp"
#include "rig.hpp"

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
