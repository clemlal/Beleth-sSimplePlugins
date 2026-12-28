// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace bsp {

struct AudioData {
    std::vector<std::vector<float>> channels;
    double sampleRate = 0.0;
    size_t frames() const { return channels.empty() ? 0 : channels[0].size(); }
};

// WAV, AIFF and FLAC. Not for the audio thread. Files longer than maxSeconds are cut.
bool loadAudioFile(const std::string& utf8Path, AudioData& out, double maxSeconds);
bool loadAudioMemory(const void* data, size_t size, AudioData& out, double maxSeconds);

// Band-limited (windowed sinc) sample rate conversion.
AudioData resample(const AudioData& in, double sampleRate);

}  // namespace bsp
