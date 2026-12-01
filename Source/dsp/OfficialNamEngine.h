#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>   // SSE2: present on every x64 CPU, so one code path for every machine
#include <string>
#include <vector>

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
            if (lc.channels <= 0 || lc.channels > 32 || lc.inputSize > 32 || lc.headSize > 32 || lc.kernelSize > 7)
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
    void setFastPath(bool on) noexcept { useFast_ = on && !fast_.empty(); }
    bool usingFastPath() const noexcept { return useFast_; }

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

    inline float processSample(float x, float userGainScale = 1.0f) noexcept
    {
        if (!ready_) return x;

        const float xIn = x * inputGainLin_ * userGainScale;
        if (useFast_)
            return processFast(xIn);
        float layerIn[32] {};
        float headBuf[32] {};
        float h[32] {};
        float hNext[32] {};
        float headAccum[32] {};
        float zRaw[64] {};
        float zAct[32] {};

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
    // FAST PATH.  The same network, the same weights, the same order of additions - computed four channels at a time.
    // The scalar code above works out one output channel after the other, each as a chain of 48 additions that have to
    // wait for one another.  Here every input value is multiplied into ALL output channels at once (weights stored
    // transposed for that), so the 16 chains run side by side.  Used for the usual case (tanh, not gated); anything
    // else keeps the scalar code.
    // ------------------------------------------------------------------------------------------------------------
    struct FastLayer
    {
        int dilation = 1, ringLen = 3, writePos = 0;
        std::vector<float> ring;    // ringLen x Cp
        std::vector<float> wT;      // for ic, for ki : Cp weights (one per output channel)
        std::vector<float> bias;    // Cp
        std::vector<float> mix;     // Cp
        std::vector<float> w1T;     // for ic : Cp weights
        std::vector<float> b1;      // Cp
    };

    struct FastArray
    {
        int ic = 1, c = 16, cp = 16, nv = 4, k = 3, hs = 1, hsp = 4;
        bool headBias = false;
        std::vector<float> rwT;     // for ic : Cp
        std::vector<FastLayer> layers;
        std::vector<float> hwT;     // for c : HSp
        std::vector<float> hb;      // HSp
    };

    void buildFast()
    {
        fast_.clear();
        useFast_ = false;
        for (size_t a = 0; a < arrays_.size(); ++a)
        {
            const auto& A = arrays_[a];
            if (A.gated || A.activation != NamActivation::Tanh || A.cc != 1) return;
            if (a > 0 && (arrays_[a - 1].hs < A.c || arrays_[a - 1].c < A.ic)) return;
            if (a == 0 && A.ic != 1) return;
        }
        fast_.resize(arrays_.size());
        for (size_t a = 0; a < arrays_.size(); ++a)
        {
            const auto& A = arrays_[a];
            auto& F = fast_[a];
            F.ic = A.ic; F.c = A.c; F.k = A.k; F.hs = A.hs; F.headBias = A.headBias;
            F.cp = (A.c + 3) & ~3; F.nv = F.cp / 4; F.hsp = (A.hs + 3) & ~3;
            const size_t C = static_cast<size_t>(A.c), CP = static_cast<size_t>(F.cp), K = static_cast<size_t>(A.k);
            F.rwT.assign(static_cast<size_t>(A.ic) * CP, 0.0f);
            for (size_t ic = 0; ic < static_cast<size_t>(A.ic); ++ic)
                for (size_t oc = 0; oc < C; ++oc)
                    F.rwT[ic * CP + oc] = A.rechannelW[oc * static_cast<size_t>(A.ic) + ic];
            F.layers.resize(A.layers.size());
            for (size_t l = 0; l < A.layers.size(); ++l)
            {
                const auto& L = A.layers[l];
                auto& G = F.layers[l];
                G.dilation = L.dilation; G.ringLen = L.ringLen; G.writePos = 0;
                G.ring.assign(static_cast<size_t>(L.ringLen) * CP, 0.0f);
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
            }
            const size_t HS = static_cast<size_t>(A.hs), HSP = static_cast<size_t>(F.hsp);
            F.hwT.assign(C * HSP, 0.0f);
            for (size_t c = 0; c < C; ++c)
                for (size_t oh = 0; oh < HS; ++oh)
                    F.hwT[c * HSP + oh] = A.headRechannelW[oh * C + c];
            F.hb.assign(HSP, 0.0f);
            if (A.headBias)
                for (size_t oh = 0; oh < HS; ++oh) F.hb[oh] = A.headRechannelB[oh];
        }
        useFast_ = true;
    }

    // e^x for 0 <= x <= 20, four at a time (Cephes expf: argument reduction by ln 2, degree-5 polynomial)
    static inline __m128 expPs(__m128 x) noexcept
    {
        __m128 fx = _mm_mul_ps(x, _mm_set1_ps(1.44269504088896341f));
        const __m128i n = _mm_cvtps_epi32(fx);                      // round to nearest
        fx = _mm_cvtepi32_ps(n);
        x = _mm_sub_ps(x, _mm_mul_ps(fx, _mm_set1_ps(0.693359375f)));
        x = _mm_sub_ps(x, _mm_mul_ps(fx, _mm_set1_ps(-2.12194440e-4f)));
        const __m128 z = _mm_mul_ps(x, x);
        __m128 y = _mm_set1_ps(1.9875691500e-4f);
        y = _mm_add_ps(_mm_mul_ps(y, x), _mm_set1_ps(1.3981999507e-3f));
        y = _mm_add_ps(_mm_mul_ps(y, x), _mm_set1_ps(8.3334519073e-3f));
        y = _mm_add_ps(_mm_mul_ps(y, x), _mm_set1_ps(4.1665795894e-2f));
        y = _mm_add_ps(_mm_mul_ps(y, x), _mm_set1_ps(1.6666665459e-1f));
        y = _mm_add_ps(_mm_mul_ps(y, x), _mm_set1_ps(5.0000001201e-1f));
        y = _mm_add_ps(_mm_add_ps(_mm_mul_ps(y, z), x), _mm_set1_ps(1.0f));
        const __m128i pow2n = _mm_slli_epi32(_mm_add_epi32(n, _mm_set1_epi32(127)), 23);
        return _mm_mul_ps(y, _mm_castsi128_ps(pow2n));
    }

    // tanh, four at a time, to float rounding accuracy (Cephes tanhf: odd polynomial below 0.625, 1 - 2/(e^2x + 1) above)
    static inline __m128 tanhPs(__m128 x) noexcept
    {
        const __m128 signMask = _mm_set1_ps(-0.0f);
        const __m128 ax = _mm_andnot_ps(signMask, x);
        const __m128 sign = _mm_and_ps(signMask, x);
        const __m128 z = _mm_mul_ps(x, x);
        __m128 p = _mm_set1_ps(-5.70498872745e-3f);
        p = _mm_add_ps(_mm_mul_ps(p, z), _mm_set1_ps(2.06390887954e-2f));
        p = _mm_add_ps(_mm_mul_ps(p, z), _mm_set1_ps(-5.37397155531e-2f));
        p = _mm_add_ps(_mm_mul_ps(p, z), _mm_set1_ps(1.33314422036e-1f));
        p = _mm_add_ps(_mm_mul_ps(p, z), _mm_set1_ps(-3.33332819422e-1f));
        const __m128 small = _mm_add_ps(x, _mm_mul_ps(_mm_mul_ps(x, z), p));
        const __m128 a2 = _mm_mul_ps(_mm_min_ps(ax, _mm_set1_ps(10.0f)), _mm_set1_ps(2.0f));
        const __m128 e = expPs(a2);
        __m128 big = _mm_sub_ps(_mm_set1_ps(1.0f), _mm_div_ps(_mm_set1_ps(2.0f), _mm_add_ps(e, _mm_set1_ps(1.0f))));
        big = _mm_or_ps(big, sign);
        const __m128 m = _mm_cmplt_ps(ax, _mm_set1_ps(0.625f));
        return _mm_or_ps(_mm_and_ps(m, small), _mm_andnot_ps(m, big));
    }

    template <int NV>
    inline void runArray(FastArray& F, const float* layerIn, const float* headIn, float xIn, float* hOut, float* headOut) noexcept
    {
        const int C = F.c, K = F.k, CP = NV * 4;
        __m128 h[NV], head[NV];
        for (int v = 0; v < NV; ++v) h[v] = _mm_setzero_ps();
        {
            const float* w = F.rwT.data();
            for (int ic = 0; ic < F.ic; ++ic)
            {
                const __m128 sc = _mm_set1_ps(layerIn[ic]);
                for (int v = 0; v < NV; ++v) h[v] = _mm_add_ps(h[v], _mm_mul_ps(_mm_loadu_ps(w + 4 * v), sc));
                w += CP;
            }
        }
        for (int v = 0; v < NV; ++v) head[v] = headIn != nullptr ? _mm_loadu_ps(headIn + 4 * v) : _mm_setzero_ps();
        const __m128 vx = _mm_set1_ps(xIn);

        for (auto& ly : F.layers)
        {
            const int pos0 = ly.writePos;
            float* ring = ly.ring.data();
            float* slot0 = ring + static_cast<size_t>(pos0) * static_cast<size_t>(CP);
            for (int v = 0; v < NV; ++v) _mm_storeu_ps(slot0 + 4 * v, h[v]);
            const float* taps[7];
            for (int ki = 0; ki < K; ++ki)
            {
                int q = pos0 - (K - 1 - ki) * ly.dilation;
                if (q < 0) q += ly.ringLen;
                taps[ki] = ring + static_cast<size_t>(q) * static_cast<size_t>(CP);
            }
            ly.writePos = (pos0 + 1 < ly.ringLen) ? (pos0 + 1) : 0;

            __m128 z[NV];
            {
                const float* b = ly.bias.data();
                const float* m = ly.mix.data();
                for (int v = 0; v < NV; ++v) z[v] = _mm_add_ps(_mm_loadu_ps(b + 4 * v), _mm_mul_ps(_mm_loadu_ps(m + 4 * v), vx));
            }
            const float* w = ly.wT.data();
            for (int ic = 0; ic < C; ++ic)
            {
                for (int ki = 0; ki < K; ++ki)
                {
                    const __m128 sc = _mm_set1_ps(taps[ki][ic]);
                    for (int v = 0; v < NV; ++v) z[v] = _mm_add_ps(z[v], _mm_mul_ps(_mm_loadu_ps(w + 4 * v), sc));
                    w += CP;
                }
            }

            alignas(16) float act[NV * 4];
            for (int v = 0; v < NV; ++v)
            {
                const __m128 t = tanhPs(z[v]);
                head[v] = _mm_add_ps(head[v], t);
                _mm_store_ps(act + 4 * v, t);
            }

            __m128 r[NV];
            {
                const float* b1 = ly.b1.data();
                for (int v = 0; v < NV; ++v) r[v] = _mm_loadu_ps(b1 + 4 * v);
            }
            const float* w1 = ly.w1T.data();
            for (int ic = 0; ic < C; ++ic)
            {
                const __m128 sc = _mm_set1_ps(act[ic]);
                for (int v = 0; v < NV; ++v) r[v] = _mm_add_ps(r[v], _mm_mul_ps(_mm_loadu_ps(w1 + 4 * v), sc));
                w1 += CP;
            }
            for (int v = 0; v < NV; ++v) h[v] = _mm_add_ps(h[v], r[v]);
        }

        alignas(16) float hd[NV * 4];
        for (int v = 0; v < NV; ++v) { _mm_store_ps(hd + 4 * v, head[v]); _mm_storeu_ps(hOut + 4 * v, h[v]); }
        const int nvh = F.hsp / 4;
        __m128 o[8];
        for (int v = 0; v < nvh; ++v) o[v] = _mm_loadu_ps(F.hb.data() + 4 * v);
        const float* hw = F.hwT.data();
        for (int c = 0; c < C; ++c)
        {
            const __m128 sc = _mm_set1_ps(hd[c]);
            for (int v = 0; v < nvh; ++v) o[v] = _mm_add_ps(o[v], _mm_mul_ps(_mm_loadu_ps(hw + 4 * v), sc));
            hw += F.hsp;
        }
        for (int v = 0; v < nvh; ++v) _mm_storeu_ps(headOut + 4 * v, o[v]);
    }

    inline float processFast(float xIn) noexcept
    {
        alignas(16) float bufA[32] {}, bufB[32] {}, headA[32] {}, headB[32] {};
        float* layerIn = bufA; float* hOut = bufB;
        float* headIn = headA; float* headOut = headB;
        layerIn[0] = xIn;
        bool hasHead = false;
        for (auto& F : fast_)
        {
            const float* hi = hasHead ? headIn : nullptr;
            switch (F.nv)
            {
                case 1: runArray<1>(F, layerIn, hi, xIn, hOut, headOut); break;
                case 2: runArray<2>(F, layerIn, hi, xIn, hOut, headOut); break;
                case 3: runArray<3>(F, layerIn, hi, xIn, hOut, headOut); break;
                case 4: runArray<4>(F, layerIn, hi, xIn, hOut, headOut); break;
                case 5: runArray<5>(F, layerIn, hi, xIn, hOut, headOut); break;
                case 6: runArray<6>(F, layerIn, hi, xIn, hOut, headOut); break;
                case 7: runArray<7>(F, layerIn, hi, xIn, hOut, headOut); break;
                default: runArray<8>(F, layerIn, hi, xIn, hOut, headOut); break;
            }
            std::swap(layerIn, hOut);
            std::swap(headIn, headOut);
            hasHead = true;
        }
        return headIn[0] * headScale_;
    }

    std::vector<FastArray> fast_;
    bool useFast_ = false;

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
