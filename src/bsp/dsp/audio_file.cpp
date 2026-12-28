// SPDX-License-Identifier: MIT
#include "bsp/dsp/audio_file.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "bsp/dsp/math.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define DRWAV_API static
#define DRWAV_PRIVATE static
#define DR_WAV_NO_STDIO
#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#define DRFLAC_API static
#define DRFLAC_PRIVATE static
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace bsp {

namespace {

constexpr unsigned kMaxChannels = 8;
constexpr double kMinRate = 8000.0, kMaxRate = 768000.0;
constexpr uintmax_t kMaxFileBytes = 512u * 1024u * 1024u;

template <typename Read>
bool readInterleaved(unsigned channels, double rate, double maxSeconds, AudioData& out, Read read) {
    if (channels == 0 || channels > kMaxChannels || rate < kMinRate || rate > kMaxRate) return false;
    out.sampleRate = rate;
    out.channels.assign(channels, {});
    // Lengths in file headers cannot be trusted, so read in chunks until the data really ends.
    const auto limit = static_cast<size_t>(maxSeconds * rate);
    std::vector<float> chunk(static_cast<size_t>(channels) * 4096);
    while (out.frames() < limit) {
        const auto got = static_cast<size_t>(read(std::min<size_t>(4096, limit - out.frames()), chunk.data()));
        if (got == 0) break;
        for (size_t i = 0; i < got; ++i)
            for (unsigned c = 0; c < channels; ++c) {
                const float v = chunk[i * channels + c];
                out.channels[c].push_back(std::isfinite(v) ? v : 0.0f);
            }
    }
    return out.frames() > 0;
}

}  // namespace

bool loadAudioMemory(const void* data, size_t size, AudioData& out, double maxSeconds) {
    drwav wav;
    if (drwav_init_memory(&wav, data, size, nullptr)) {
        const bool ok = readInterleaved(wav.channels, wav.sampleRate, maxSeconds, out,
                                        [&](size_t n, float* to) { return drwav_read_pcm_frames_f32(&wav, n, to); });
        drwav_uninit(&wav);
        return ok;
    }
    if (drflac* flac = drflac_open_memory(data, size, nullptr)) {
        const bool ok = readInterleaved(flac->channels, flac->sampleRate, maxSeconds, out,
                                        [&](size_t n, float* to) { return drflac_read_pcm_frames_f32(flac, n, to); });
        drflac_close(flac);
        return ok;
    }
    return false;
}

bool loadAudioFile(const std::string& utf8Path, AudioData& out, double maxSeconds) {
#if defined(_WIN32)
    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
#else
    const std::filesystem::path path(utf8Path);
#endif
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return false;
    if (std::filesystem::file_size(path, error) > kMaxFileBytes || error) return false;
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return !bytes.empty() && loadAudioMemory(bytes.data(), bytes.size(), out, maxSeconds);
}

AudioData loadChosenAudio(const BuiltInAudio* builtIn, size_t count, int choice, const std::string& file,
                          double maxSeconds) {
    AudioData data;
    if (choice > 0 && static_cast<size_t>(choice) <= count)
        loadAudioMemory(builtIn[choice - 1].data, builtIn[choice - 1].size, data, maxSeconds);
    else if (!file.empty())
        loadAudioFile(file, data, maxSeconds);
    return data;
}

AudioData resample(const AudioData& in, double sampleRate) {
    if (in.sampleRate == sampleRate || in.frames() == 0) return in;
    AudioData out;
    out.sampleRate = sampleRate;
    const double step = in.sampleRate / sampleRate;
    const double cutoff = std::min(1.0, 1.0 / step) * 0.97;
    const int radius = static_cast<int>(std::ceil(24.0 / cutoff));
    const auto frames = static_cast<size_t>(std::ceil(static_cast<double>(in.frames()) / step));

    // Tabulated kernel: evaluating sines for every output sample would make long files slow to open.
    constexpr int kOversampling = 512;
    std::vector<float> kernel(static_cast<size_t>(radius * kOversampling + 2), 0.0f);
    for (size_t i = 0; i + 1 < kernel.size(); ++i) {
        const double x = static_cast<double>(i) / kOversampling;
        const double phase = kPi * x * cutoff;
        const double sinc = x == 0.0 ? 1.0 : std::sin(phase) / phase;
        const double w = kPi * x / radius;
        kernel[i] = static_cast<float>(cutoff * sinc * (0.42 + 0.5 * std::cos(w) + 0.08 * std::cos(2.0 * w)));
    }
    for (const std::vector<float>& source : in.channels) {
        std::vector<float> result(frames);
        const auto length = static_cast<long long>(source.size());
        for (size_t i = 0; i < frames; ++i) {
            const double center = static_cast<double>(i) * step;
            const auto first = std::max(0LL, static_cast<long long>(std::ceil(center - radius)));
            const auto last = std::min(length - 1, static_cast<long long>(std::floor(center + radius)));
            double sum = 0.0;
            for (long long n = first; n <= last; ++n) {
                const double at = std::fabs(static_cast<double>(n) - center) * kOversampling;
                const auto index = std::min(static_cast<size_t>(at), kernel.size() - 2);
                const double fraction = at - static_cast<double>(index);
                const double weight = kernel[index] + fraction * (kernel[index + 1] - kernel[index]);
                sum += static_cast<double>(source[static_cast<size_t>(n)]) * weight;
            }
            result[i] = static_cast<float>(sum);
        }
        out.channels.push_back(std::move(result));
    }
    return out;
}

}  // namespace bsp
