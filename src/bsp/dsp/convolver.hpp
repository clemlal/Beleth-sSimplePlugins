// SPDX-License-Identifier: MIT
// Zero-latency convolution. The start of the impulse response runs as a plain FIR, the rest through FFT partitions
// that grow with distance, so nothing ever has to be delayed. Method: W. G. Gardner, "Efficient Convolution without
// Input-Output Delay", J. Audio Eng. Soc. 43(3), 1995.
#pragma once

#include <memory>
#include <vector>

#include "bsp/dsp/fft.hpp"

namespace bsp {

// Convolves with impulse[block ..] in equal partitions. Overlap-save delays the result by one block, which is exactly
// the part of the response the previous stage already covered.
class PartitionedStage {
public:
    PartitionedStage(const float* impulse, size_t length, uint32_t block)
        : block_(block), fft_(2 * block), partitions_((length + block - 1) / block) {
        const size_t bins = fft_.bins();
        filterRe_.assign(partitions_ * bins, 0.0f);
        filterIm_.assign(partitions_ * bins, 0.0f);
        historyRe_.assign(partitions_ * bins, 0.0f);
        historyIm_.assign(partitions_ * bins, 0.0f);
        sumRe_.assign(bins, 0.0f);
        sumIm_.assign(bins, 0.0f);
        input_.assign(2 * block, 0.0f);
        result_.assign(2 * block, 0.0f);
        std::vector<float> padded(2 * block);
        for (size_t p = 0; p < partitions_; ++p) {
            std::fill(padded.begin(), padded.end(), 0.0f);
            const size_t offset = p * block;
            std::copy(impulse + offset, impulse + std::min(length, offset + block), padded.begin());
            fft_.forward(padded.data(), &filterRe_[p * bins], &filterIm_[p * bins]);
        }
    }

    void reset() {
        for (auto* v : {&historyRe_, &historyIm_, &input_, &result_}) std::fill(v->begin(), v->end(), 0.0f);
        position_ = 0;
    }

    float process(float sample) {
        const float output = result_[block_ + position_];
        input_[block_ + position_] = sample;
        if (++position_ == block_) {
            position_ = 0;
            transformBlock();
        }
        return output;
    }

private:
    void transformBlock() {
        const size_t bins = fft_.bins();
        newest_ = newest_ == 0 ? partitions_ - 1 : newest_ - 1;
        fft_.forward(input_.data(), &historyRe_[newest_ * bins], &historyIm_[newest_ * bins]);
        std::copy(input_.begin() + block_, input_.end(), input_.begin());

        std::fill(sumRe_.begin(), sumRe_.end(), 0.0f);
        std::fill(sumIm_.begin(), sumIm_.end(), 0.0f);
        float* sumRe = sumRe_.data();
        float* sumIm = sumIm_.data();
        for (size_t p = 0; p < partitions_; ++p) {
            const size_t slot = (newest_ + p) % partitions_;
            const float* xRe = &historyRe_[slot * bins];
            const float* xIm = &historyIm_[slot * bins];
            const float* hRe = &filterRe_[p * bins];
            const float* hIm = &filterIm_[p * bins];
            for (size_t k = 0; k < bins; ++k) {
                sumRe[k] += xRe[k] * hRe[k] - xIm[k] * hIm[k];
                sumIm[k] += xRe[k] * hIm[k] + xIm[k] * hRe[k];
            }
        }
        fft_.inverse(sumRe, sumIm, result_.data());
    }

    uint32_t block_;
    RealFft fft_;
    size_t partitions_, newest_ = 0;
    uint32_t position_ = 0;
    std::vector<float> filterRe_, filterIm_, historyRe_, historyIm_, sumRe_, sumIm_, input_, result_;
};

class Convolver {
public:
    explicit Convolver(const std::vector<float>& impulse) {
        const size_t headLength = std::min<size_t>(kHead, impulse.size());
        // Reversed, so the FIR loop runs forward over the history.
        head_.assign(kHead, 0.0f);
        for (size_t i = 0; i < headLength; ++i) head_[kHead - 1 - i] = impulse[i];
        history_.assign(2 * kHead, 0.0f);
        size_t begin = kHead;
        for (uint32_t block = kHead; begin < impulse.size(); block *= kGrowth) {
            const bool last = block >= kLargest;
            const size_t end =
                last ? impulse.size() : std::min<size_t>(impulse.size(), static_cast<size_t>(block) * kGrowth);
            stages_.push_back(std::make_unique<PartitionedStage>(impulse.data() + begin, end - begin, block));
            begin = end;
        }
    }

    void reset() {
        std::fill(history_.begin(), history_.end(), 0.0f);
        for (auto& stage : stages_) stage->reset();
    }

    float process(float sample) {
        history_[position_] = history_[position_ + kHead] = sample;
        position_ = (position_ + 1) % kHead;
        const float* oldest = history_.data() + position_;
        float sums[4] = {};
        for (uint32_t i = 0; i < kHead; i += 4)
            for (uint32_t lane = 0; lane < 4; ++lane) sums[lane] += oldest[i + lane] * head_[i + lane];
        float output = sums[0] + sums[1] + sums[2] + sums[3];
        for (auto& stage : stages_) output += stage->process(sample);
        return output;
    }

private:
    static constexpr uint32_t kHead = 64, kGrowth = 8, kLargest = 4096;
    std::vector<float> head_, history_;
    uint32_t position_ = 0;
    std::vector<std::unique_ptr<PartitionedStage>> stages_;
};

}  // namespace bsp
