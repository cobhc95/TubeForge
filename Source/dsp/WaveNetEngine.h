#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace tubforge
{

struct WaveNetBlockWeights
{
    int dilation = 1;
    std::vector<float> convW; // [2*C, C, 3] flattened
    std::vector<float> convB; // [2*C]
    std::vector<float> mixW;  // [C, C]
    std::vector<float> mixB;  // [C]
    std::vector<float> skipW; // [C, C]
    std::vector<float> skipB; // [C]
};

struct WaveNetWeights
{
    bool valid = false;
    int channels = 0;
    float inGain = 16.0f;
    std::vector<float> inProjW; // [C]
    std::vector<float> inProjB; // [C]
    std::vector<float> headW;   // [C]
    std::vector<float> headB;   // [1]
    std::vector<WaveNetBlockWeights> blocks;
};

// Zero-latency sample-by-sample causal NAM-style Dilated WaveNet inference in native C++
class WaveNetEngine
{
public:
    void loadWeights(const WaveNetWeights& w)
    {
        weights_ = w;
        const int C = w.channels;
        blockStates_.clear();
        if (!w.valid || C <= 0 || C > 32)
        {
            ready_ = false;
            return;
        }

        blockStates_.resize(w.blocks.size());
        for (size_t b = 0; b < w.blocks.size(); ++b)
        {
            const int d = std::max(1, w.blocks[b].dilation);
            const int ringLen = 2 * d + 1;
            blockStates_[b].ringLen = ringLen;
            blockStates_[b].dilation = d;
            blockStates_[b].writePos = 0;
            blockStates_[b].ring.assign(static_cast<size_t>(ringLen * C), 0.0f);
        }
        ready_ = true;
    }

    bool isReady() const noexcept { return ready_; }

    void reset() noexcept
    {
        for (auto& st : blockStates_)
        {
            std::fill(st.ring.begin(), st.ring.end(), 0.0f);
            st.writePos = 0;
        }
    }

    inline float processSample(float x, float gainScale = 1.0f) noexcept
    {
        if (!ready_) return x;

        const int C = weights_.channels;
        const float ig = weights_.inGain * gainScale;
        const float u = std::tanh(x * ig * 0.25f) * 2.0f + x * ig * 0.5f;

        float h[32];
        float skipSum[32];
        float hNext[32];
        float z[32];
        float fg[64];

        for (int c = 0; c < C; ++c)
        {
            h[c] = weights_.inProjW[c] * u + weights_.inProjB[c];
            skipSum[c] = 0.0f;
        }

        for (size_t b = 0; b < weights_.blocks.size(); ++b)
        {
            const auto& bw = weights_.blocks[b];
            auto& st = blockStates_[b];
            const int ringLen = st.ringLen;
            const int d = st.dilation;
            const int pos0 = st.writePos;

            // Write current h into ring at pos0
            float* curSlot = &st.ring[static_cast<size_t>(pos0 * C)];
            for (int c = 0; c < C; ++c) curSlot[c] = h[c];

            int pos1 = pos0 - d;
            if (pos1 < 0) pos1 += ringLen;
            int pos2 = pos0 - 2 * d;
            if (pos2 < 0) pos2 += ringLen;

            const float* slot_t0 = curSlot;                                 // t
            const float* slot_t1 = &st.ring[static_cast<size_t>(pos1 * C)]; // t - d
            const float* slot_t2 = &st.ring[static_cast<size_t>(pos2 * C)]; // t - 2*d

            // Advance ring pointer
            st.writePos = (pos0 + 1 < ringLen) ? (pos0 + 1) : 0;

            // Dilated Conv1d(C -> 2*C, k=3): k=0 -> t-2d, k=1 -> t-d, k=2 -> t
            const int twoC = 2 * C;
            const float* cw = bw.convW.data();
            for (int oc = 0; oc < twoC; ++oc)
            {
                float acc = bw.convB[oc];
                const float* row = cw + oc * C * 3;
                for (int ic = 0; ic < C; ++ic)
                {
                    acc += row[ic * 3 + 0] * slot_t2[ic]
                         + row[ic * 3 + 1] * slot_t1[ic]
                         + row[ic * 3 + 2] * slot_t0[ic];
                }
                fg[oc] = acc;
            }

            // Gated activation: tanh(f) * sigmoid(g)
            for (int c = 0; c < C; ++c)
            {
                const float f = std::tanh(fg[c]);
                const float g = 1.0f / (1.0f + std::exp(-fg[c + C]));
                z[c] = f * g;
            }

            // 1x1 mix (residual) & 1x1 skip
            const float* mw = bw.mixW.data();
            const float* sw = bw.skipW.data();
            for (int oc = 0; oc < C; ++oc)
            {
                float accM = bw.mixB[oc];
                float accS = bw.skipB[oc];
                const float* mRow = mw + oc * C;
                const float* sRow = sw + oc * C;
                for (int ic = 0; ic < C; ++ic)
                {
                    accM += mRow[ic] * z[ic];
                    accS += sRow[ic] * z[ic];
                }
                hNext[oc] = h[oc] + accM;
                skipSum[oc] += accS;
            }
            for (int c = 0; c < C; ++c) h[c] = hNext[c];
        }

        // Head: 1x1 conv over SiLU(skipSum)
        float out = weights_.headB[0];
        for (int c = 0; c < C; ++c)
        {
            const float s = skipSum[c];
            const float silu = s / (1.0f + std::exp(-s));
            out += weights_.headW[c] * silu;
        }
        return out;
    }

private:
    struct BlockState
    {
        int dilation = 1;
        int ringLen = 3;
        int writePos = 0;
        std::vector<float> ring;
    };

    WaveNetWeights weights_;
    std::vector<BlockState> blockStates_;
    bool ready_ = false;
};

} // namespace tubforge
