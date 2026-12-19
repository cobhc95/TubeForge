#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <intrin.h>      // __cpuid, _xgetbv
#include <string>
#include <vector>

#include "NamKernel.h"

namespace tubforge
{

enum class NamActivation
{
    Tanh = 0,
    ReLU = 1,
    SiLU = 2,
    LeakyReLU = 3
};

struct NamLayerConfig
{
    int inputSize = 1;
    int conditionSize = 1;
    int headSize = 1;
    int channels = 16;
    int kernelSize = 3;
    std::vector<int> dilations;
    NamActivation activation = NamActivation::Tanh;
    bool gated = false;
    bool headBias = false;
};

struct OfficialNamWeights
{
    bool valid = false;
    double sampleRate = 48000.0;
    float inputGainDb = 0.0f;
    float preHpfHz = 0.0f;
    float preMidDb = 0.0f;
    float preMidHz = 1100.0f;
    float preAttackBoost = 0.0f;   // Stage 1: Dry-DI pick transient clarity enhancer (0.0 .. 2.5)
    float preSustainTight = 0.0f;  // Stage 1: Dynamic low-end intermodulation cleaner (0.0 .. 1.0)
    float headScale = 0.02f;
    std::string modelName;
    std::vector<NamLayerConfig> layerConfigs;
    std::vector<float> weights; // Raw flat weight array straight from .nam JSON!
};

// Exact zero-latency sample-by-sample C++20 implementation of official NAM v0.5.0 WaveNet
class OfficialNamEngine
{
public:
    bool load(const OfficialNamWeights& nw)
    {
        ready_ = false;
        arrays_.clear();
        if (!nw.valid || nw.layerConfigs.empty() || nw.weights.empty())
            return false;

        headScale_ = nw.headScale;
        inputGainLin_ = std::pow(10.0f, nw.inputGainDb / 20.0f);
        modelSr_ = (nw.sampleRate > 8000.0) ? nw.sampleRate : 48000.0;

        size_t pos = 0;
        const auto& W = nw.weights;

        auto take = [&](std::vector<float>& dst, size_t n) -> bool {
            if (pos + n > W.size()) return false;
            dst.assign(W.begin() + static_cast<std::ptrdiff_t>(pos),
                       W.begin() + static_cast<std::ptrdiff_t>(pos + n));
            pos += n;
            return true;
        };

        arrays_.resize(nw.layerConfigs.size());
        for (size_t a = 0; a < nw.layerConfigs.size(); ++a)
        {
            const auto& lc = nw.layerConfigs[a];
            if (lc.channels <= 0 || lc.channels > 64 || lc.inputSize > 64 || lc.headSize > 64 || lc.kernelSize > 7)
                return false;

            auto& arr = arrays_[a];
            arr.ic = lc.inputSize;
            arr.cc = lc.conditionSize;
            arr.c = lc.channels;
            arr.hs = lc.headSize;
            arr.k = lc.kernelSize;
            arr.gated = lc.gated;
            arr.headBias = lc.headBias;
            arr.activation = lc.activation;
            arr.oc = lc.channels * (lc.gated ? 2 : 1);

            if (!take(arr.rechannelW, static_cast<size_t>(arr.c * arr.ic)))
                return false;

            arr.layers.resize(lc.dilations.size());
            for (size_t l = 0; l < lc.dilations.size(); ++l)
            {
                auto& ly = arr.layers[l];
                ly.dilation = std::max(1, lc.dilations[l]);
                ly.ringLen = (arr.k - 1) * ly.dilation + 1;
                ly.writePos = 0;
                ly.ring.assign(static_cast<size_t>(ly.ringLen * arr.c), 0.0f);

                if (!take(ly.convW, static_cast<size_t>(arr.oc * arr.c * arr.k))) return false;
                if (!take(ly.convB, static_cast<size_t>(arr.oc))) return false;
                if (!take(ly.mixinW, static_cast<size_t>(arr.oc * arr.cc))) return false;
                if (!take(ly.c1x1W, static_cast<size_t>(arr.c * arr.c))) return false;
                if (!take(ly.c1x1B, static_cast<size_t>(arr.c))) return false;
            }

            if (!take(arr.headRechannelW, static_cast<size_t>(arr.hs * arr.c)))
                return false;
            if (arr.headBias)
            {
                if (!take(arr.headRechannelB, static_cast<size_t>(arr.hs)))
                    return false;
            }
        }

        if (pos < W.size())
            headScale_ = W[pos];

        buildFast();
        ready_ = true;
        return true;
    }

    bool isReady() const noexcept { return ready_; }
    double modelSampleRate() const noexcept { return modelSr_; }

    // false = the plain one-channel-at-a-time code (kept for checking the fast path against it)
    // AVX registers usable: the processor has them and the operating system saves them
    static bool cpuHasAvx() noexcept
    {
        int r[4];
        __cpuid(r, 1);
        if ((r[2] & (1 << 27)) == 0 || (r[2] & (1 << 28)) == 0) return false;
        return (_xgetbv(0) & 0x6) == 0x6;
    }

    static bool cpuHasAvx2Fma() noexcept
    {
        if (!cpuHasAvx()) return false;
        int r[4];
        __cpuid(r, 1);
        if ((r[2] & (1 << 12)) == 0) return false;       // FMA3
        __cpuidex(r, 7, 0);
        return (r[1] & (1 << 5)) != 0;                   // AVX2
    }

    void setFastPath(bool on) noexcept { useFast_ = on && !fast_.empty(); }
    // false = SSE registers even on a processor with AVX (for checking the two against each other)
    void setAvx(bool on) noexcept { useAvx_ = on && cpuHasAvx(); useAvx2_ = on && cpuHasAvx2Fma(); }
    bool usingAvx() const noexcept { return useFast_ && useAvx_; }

    void reset() noexcept
    {
        for (auto& arr : arrays_)
        {
            for (auto& ly : arr.layers)
            {
                std::fill(ly.ring.begin(), ly.ring.end(), 0.0f);
                ly.writePos = 0;
            }
        }
        for (auto& arr : fast_)
        {
            for (auto& ly : arr.layers)
            {
                std::fill(ly.ring.begin(), ly.ring.end(), 0.0f);
                ly.writePos = 0;
            }
        }
    }

    // n samples at once: what processSample gives for each of them in turn, bit for bit (in and out may be the same)
    inline void processBlock(const float* in, float* out, int n, float userGainScale = 1.0f) noexcept
    {
        if (!ready_ || !useFast_)
        {
            for (int i = 0; i < n; ++i) out[i] = processSample(in[i], userGainScale);
            return;
        }
        float scaled[64];
        for (int pos = 0; pos < n; pos += 64)
        {
            const int m = std::min(64, n - pos);
            for (int i = 0; i < m; ++i) scaled[i] = in[pos + i] * inputGainLin_ * userGainScale;
            runFast(scaled, out + pos, m);
        }
    }

    inline float processSample(float x, float userGainScale = 1.0f) noexcept
    {
        if (!ready_) return x;

        const float xIn = x * inputGainLin_ * userGainScale;
        if (useFast_)
        {
            float y = 0.0f;
            runFast(&xIn, &y, 1);
            return y;
        }
        float layerIn[64] {};
        float headBuf[64] {};
        float h[64] {};
        float hNext[64] {};
        float headAccum[64] {};
        float zRaw[128] {};
        float zAct[64] {};

        layerIn[0] = xIn;
        bool hasHeadIn = false;

        for (size_t a = 0; a < arrays_.size(); ++a)
        {
            auto& arr = arrays_[a];
            const int C = arr.c;
            const int IC = arr.ic;
            const int OC = arr.oc;
            const int K = arr.k;
            const int HS = arr.hs;

            // 1. rechannel(layerIn) -> h
            const float* rw = arr.rechannelW.data();
            for (int oc = 0; oc < C; ++oc)
            {
                float acc = 0.0f;
                const float* row = rw + oc * IC;
                for (int ic = 0; ic < IC; ++ic)
                    acc += row[ic] * layerIn[ic];
                h[oc] = acc;
            }

            // Initialize headAccum from previous array's head output (or zeros for array 0)
            if (hasHeadIn)
            {
                for (int c = 0; c < C; ++c) headAccum[c] = headBuf[c];
            }
            else
            {
                for (int c = 0; c < C; ++c) headAccum[c] = 0.0f;
            }

            // 2. Dilated causal layers
            for (size_t l = 0; l < arr.layers.size(); ++l)
            {
                auto& ly = arr.layers[l];
                const int ringLen = ly.ringLen;
                const int d = ly.dilation;
                const int pos0 = ly.writePos;

                float* slot0 = &ly.ring[static_cast<size_t>(pos0 * C)];
                for (int c = 0; c < C; ++c) slot0[c] = h[c];

                // Tap pointers for k = 0 .. K-1 (k=0 is oldest: t-(K-1)*d, k=K-1 is newest: t)
                const float* taps[7];
                for (int ki = 0; ki < K; ++ki)
                {
                    int offset = (K - 1 - ki) * d;
                    int p = pos0 - offset;
                    if (p < 0) p += ringLen;
                    taps[ki] = &ly.ring[static_cast<size_t>(p * C)];
                }
                ly.writePos = (pos0 + 1 < ringLen) ? (pos0 + 1) : 0;

                // conv(h) + input_mixin(xIn)
                const float* cw = ly.convW.data();
                const float* cb = ly.convB.data();
                const float* mw = ly.mixinW.data();
                for (int oc = 0; oc < OC; ++oc)
                {
                    float acc = cb[oc] + mw[oc] * xIn;
                    const float* ocBase = cw + oc * C * K;
                    for (int ic = 0; ic < C; ++ic)
                    {
                        const float* kRow = ocBase + ic * K;
                        for (int ki = 0; ki < K; ++ki)
                            acc += kRow[ki] * taps[ki][ic];
                    }
                    zRaw[oc] = acc;
                }

                // Activation
                if (arr.gated)
                {
                    for (int c = 0; c < C; ++c)
                        zAct[c] = std::tanh(zRaw[c]) / (1.0f + std::exp(-zRaw[c + C]));
                }
                else
                {
                    switch (arr.activation)
                    {
                        case NamActivation::Tanh:
                            for (int c = 0; c < C; ++c) zAct[c] = std::tanh(zRaw[c]);
                            break;
                        case NamActivation::ReLU:
                            for (int c = 0; c < C; ++c) zAct[c] = (zRaw[c] > 0.0f) ? zRaw[c] : 0.0f;
                            break;
                        case NamActivation::SiLU:
                            for (int c = 0; c < C; ++c) zAct[c] = zRaw[c] / (1.0f + std::exp(-zRaw[c]));
                            break;
                        case NamActivation::LeakyReLU:
                            for (int c = 0; c < C; ++c) zAct[c] = (zRaw[c] > 0.0f) ? zRaw[c] : (0.01f * zRaw[c]);
                            break;
                    }
                }

                // Accumulate head & apply 1x1 residual
                const float* w1 = ly.c1x1W.data();
                const float* b1 = ly.c1x1B.data();
                for (int oc = 0; oc < C; ++oc)
                {
                    headAccum[oc] += zAct[oc];
                    float acc = b1[oc];
                    const float* row = w1 + oc * C;
                    for (int ic = 0; ic < C; ++ic)
                        acc += row[ic] * zAct[ic];
                    hNext[oc] = h[oc] + acc;
                }
                for (int c = 0; c < C; ++c) h[c] = hNext[c];
            }

            // 3. head_rechannel(headAccum) -> headBuf
            const float* hrw = arr.headRechannelW.data();
            for (int oh = 0; oh < HS; ++oh)
            {
                float acc = arr.headBias ? arr.headRechannelB[oh] : 0.0f;
                const float* row = hrw + oh * C;
                for (int c = 0; c < C; ++c)
                    acc += row[c] * headAccum[c];
                headBuf[oh] = acc;
            }
            hasHeadIn = true;

            // Pass h as layerIn to next array
            for (int c = 0; c < C; ++c) layerIn[c] = h[c];
        }

        return headBuf[0] * headScale_;
    }

private:
    // ------------------------------------------------------------------------------------------------------------
    // FAST PATH.  The same network, the same weights, the same order of additions (NamKernel.h): all output channels
    // of a layer at once, several samples side by side, on SSE or AVX registers.  Used for the usual case (tanh, not
    // gated); anything else keeps the scalar code above.  This class owns the weights and the history rings in the
    // layout the kernel wants; refs_ is the kernel's view of them.
    // ------------------------------------------------------------------------------------------------------------
    struct FastLayer
    {
        int writePos = 0;
        std::vector<float> ring;    // ringLen x Cp
        std::vector<float> wT;      // for ic, for ki : Cp weights (one per output channel)
        std::vector<float> bias;    // Cp
        std::vector<float> mix;     // Cp
        std::vector<float> w1T;     // for ic : Cp weights
        std::vector<float> b1;      // Cp
    };

    struct FastArray
    {
        std::vector<float> rwT;     // for ic : Cp
        std::vector<FastLayer> layers;
        std::vector<float> hwT;     // for c : HS
        std::vector<float> hb;      // HS
        std::vector<namkernel::LayerRef> layerRefs;
    };

    void buildFast()
    {
        fast_.clear();
        refs_.clear();
        useFast_ = false;
        for (size_t a = 0; a < arrays_.size(); ++a)
        {
            const auto& A = arrays_[a];
            if (A.gated || A.activation != NamActivation::Tanh || A.cc != 1) return;
            if (A.c > namkernel::kMaxCh || A.hs > namkernel::kMaxCh || A.k > 8) return;
            if (a > 0 && (arrays_[a - 1].hs < ((A.c + 7) & ~7) || arrays_[a - 1].c < A.ic)) return;
            if (a == 0 && A.ic != 1) return;
        }
        fast_.resize(arrays_.size());
        refs_.resize(arrays_.size());
        for (size_t a = 0; a < arrays_.size(); ++a)
        {
            const auto& A = arrays_[a];
            auto& F = fast_[a];
            // channels padded to a multiple of 8 with zero weights: whole SSE (4) and AVX (8) registers
            const size_t C = static_cast<size_t>(A.c), CP = (C + 7) & ~static_cast<size_t>(7), K = static_cast<size_t>(A.k);
            F.rwT.assign(static_cast<size_t>(A.ic) * CP, 0.0f);
            for (size_t ic = 0; ic < static_cast<size_t>(A.ic); ++ic)
                for (size_t oc = 0; oc < C; ++oc)
                    F.rwT[ic * CP + oc] = A.rechannelW[oc * static_cast<size_t>(A.ic) + ic];
            F.layers.resize(A.layers.size());
            F.layerRefs.resize(A.layers.size());
            for (size_t l = 0; l < A.layers.size(); ++l)
            {
                const auto& L = A.layers[l];
                auto& G = F.layers[l];
                // kGroup slots more than the convolution reaches back: a group of samples is written before it is read
                const int ringLen = L.ringLen + namkernel::kGroup;
                G.writePos = 0;
                G.ring.assign(static_cast<size_t>(ringLen) * CP, 0.0f);
                G.wT.assign(C * K * CP, 0.0f);
                for (size_t ic = 0; ic < C; ++ic)
                    for (size_t ki = 0; ki < K; ++ki)
                        for (size_t oc = 0; oc < C; ++oc)
                            G.wT[(ic * K + ki) * CP + oc] = L.convW[(oc * C + ic) * K + ki];
                G.bias.assign(CP, 0.0f); G.mix.assign(CP, 0.0f); G.b1.assign(CP, 0.0f);
                for (size_t oc = 0; oc < C; ++oc) { G.bias[oc] = L.convB[oc]; G.mix[oc] = L.mixinW[oc]; G.b1[oc] = L.c1x1B[oc]; }
                G.w1T.assign(C * CP, 0.0f);
                for (size_t ic = 0; ic < C; ++ic)
                    for (size_t oc = 0; oc < C; ++oc)
                        G.w1T[ic * CP + oc] = L.c1x1W[oc * C + ic];

                auto& R = F.layerRefs[l];
                R.dilation = L.dilation; R.ringLen = ringLen; R.writePos = &G.writePos; R.ring = G.ring.data();
                R.wT = G.wT.data(); R.bias = G.bias.data(); R.mix = G.mix.data(); R.w1T = G.w1T.data(); R.b1 = G.b1.data();
            }
            const size_t HS = static_cast<size_t>(A.hs);
            F.hwT.assign(C * HS, 0.0f);
            for (size_t c = 0; c < C; ++c)
                for (size_t oh = 0; oh < HS; ++oh)
                    F.hwT[c * HS + oh] = A.headRechannelW[oh * C + c];
            F.hb.assign(HS, 0.0f);
            if (A.headBias)
                for (size_t oh = 0; oh < HS; ++oh) F.hb[oh] = A.headRechannelB[oh];

            auto& R = refs_[a];
            R.ic = A.ic; R.c = A.c; R.cp = static_cast<int>(CP); R.k = A.k; R.hs = A.hs;
            R.numLayers = static_cast<int>(F.layerRefs.size());
            R.rwT = F.rwT.data(); R.layers = F.layerRefs.data(); R.hwT = F.hwT.data(); R.hb = F.hb.data();
        }
        useFast_ = true;
    }

    // n samples (already scaled) through the fast path, kGroup at a time
    inline void runFast(const float* x, float* y, int n) noexcept
    {
        const auto* refs = refs_.data();
        const int numArrays = static_cast<int>(refs_.size());
        for (int i = 0; i < n; i += namkernel::kGroup)
        {
            const int count = std::min(namkernel::kGroup, n - i);
            if (useAvx2_)
                namkernel::runGroupAvx2(refs, numArrays, x + i, y + i, count, headScale_);
            else if (useAvx_)
                namkernel::runGroupAvx(refs, numArrays, x + i, y + i, count, headScale_);
            else
                namkernel::runGroup<namkernel::VecSse>(refs, numArrays, x + i, y + i, count, headScale_);
        }
    }

    std::vector<FastArray> fast_;
    std::vector<namkernel::ArrayRef> refs_;
    bool useFast_ = false;
    bool useAvx_ = cpuHasAvx();
    bool useAvx2_ = cpuHasAvx2Fma();

    struct LayerState
    {
        int dilation = 1;
        int ringLen = 3;
        int writePos = 0;
        std::vector<float> ring;
        std::vector<float> convW;
        std::vector<float> convB;
        std::vector<float> mixinW;
        std::vector<float> c1x1W;
        std::vector<float> c1x1B;
    };

    struct LayerArrayState
    {
        int ic = 1, cc = 1, c = 16, hs = 1, k = 3, oc = 16;
        bool gated = false, headBias = false;
        NamActivation activation = NamActivation::Tanh;
        std::vector<float> rechannelW;
        std::vector<LayerState> layers;
        std::vector<float> headRechannelW;
        std::vector<float> headRechannelB;
    };

    std::vector<LayerArrayState> arrays_;
    float headScale_ = 0.02f;
    float inputGainLin_ = 1.0f;
    double modelSr_ = 48000.0;
    bool ready_ = false;
};

} // namespace tubforge
