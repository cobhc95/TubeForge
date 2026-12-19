#pragma once

// The inner loops of the NAM WaveNet (OfficialNamEngine), written once for any register width.
//
// One sample is, per output channel, a chain of additions that each wait for the one before: the processor spends most
// of its time waiting, not computing.  Two things shorten the wait without changing a single product or the order of
// a single addition:
//   - all output channels at once: every input value is multiplied into ALL output channels (weights stored
//     transposed for that), so the channels' chains run side by side;
//   - several samples at once: the network only looks backwards, so M consecutive samples can go through a layer
//     together (the layer's input for all of them is known before the layer runs).
// Vec says how wide a register is: VecSse (4 channels, below) or VecAvx (8 channels, NamKernelAvx.cpp, compiled for
// AVX and chosen at run time).  Per channel and per sample both do the same IEEE single-precision operations in the
// same order, so their output is the same bit for bit.
//
// This header is also compiled into the AVX file, so it uses nothing but intrinsics and plain loops: no standard
// library functions (the linker might otherwise keep an AVX-encoded copy of one for everybody).

#include <emmintrin.h>

namespace tubforge::namkernel
{

constexpr int kMaxCh = 64;       // channels per layer array (after padding)
constexpr int kGroup = 8;        // samples handed over together

// One dilated layer: its history ring and weights.  Per-channel rows are cp floats long (padded with zeros).
struct LayerRef
{
    int dilation = 1, ringLen = 0;
    int* writePos = nullptr;
    float* ring = nullptr;           // ringLen x cp : the layer's INPUT at the last ringLen samples
    const float* wT = nullptr;       // for ic, for ki : cp weights (one per output channel)
    const float* bias = nullptr;     // cp
    const float* mix = nullptr;      // cp : weight of the network's input sample
    const float* w1T = nullptr;      // for ic : cp weights (the 1x1 convolution)
    const float* b1 = nullptr;       // cp
};

struct ArrayRef
{
    int ic = 1, c = 16, cp = 16, k = 3, hs = 1, numLayers = 0;
    const float* rwT = nullptr;      // for ic : cp (rechannel)
    const LayerRef* layers = nullptr;
    const float* hwT = nullptr;      // for c : hs (head rechannel)
    const float* hb = nullptr;       // hs (zeros when the array has no head bias)
};

struct VecSse
{
    using V = __m128;
    using Vi = __m128i;
    static constexpr int W = 4;
    static inline V zero() noexcept { return _mm_setzero_ps(); }
    static inline V load(const float* p) noexcept { return _mm_loadu_ps(p); }
    static inline void store(float* p, V v) noexcept { _mm_storeu_ps(p, v); }
    static inline V set1(float x) noexcept { return _mm_set1_ps(x); }
    static inline V add(V a, V b) noexcept { return _mm_add_ps(a, b); }
    static inline V sub(V a, V b) noexcept { return _mm_sub_ps(a, b); }
    static inline V mul(V a, V b) noexcept { return _mm_mul_ps(a, b); }
    static inline V fmadd(V a, V b, V c) noexcept { return _mm_add_ps(_mm_mul_ps(a, b), c); }
    static inline V div(V a, V b) noexcept { return _mm_div_ps(a, b); }
    static inline V min(V a, V b) noexcept { return _mm_min_ps(a, b); }
    static inline V and_(V a, V b) noexcept { return _mm_and_ps(a, b); }
    static inline V andnot(V a, V b) noexcept { return _mm_andnot_ps(a, b); }     // (~a) & b
    static inline V or_(V a, V b) noexcept { return _mm_or_ps(a, b); }
    static inline V less(V a, V b) noexcept { return _mm_cmplt_ps(a, b); }
    static inline Vi roundToInt(V a) noexcept { return _mm_cvtps_epi32(a); }      // round to nearest
    static inline V toFloat(Vi a) noexcept { return _mm_cvtepi32_ps(a); }
    static inline V pow2(Vi n) noexcept                                          // 2^n as a float
    {
        return _mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(n, _mm_set1_epi32(127)), 23));
    }
};

// e^x for 0 <= x <= 20 (Cephes expf: argument reduction by ln 2, degree-5 polynomial)
template <class Vec>
static inline typename Vec::V expV(typename Vec::V x) noexcept
{
    using V = typename Vec::V;
    V fx = Vec::mul(x, Vec::set1(1.44269504088896341f));
    const typename Vec::Vi n = Vec::roundToInt(fx);
    fx = Vec::toFloat(n);
    x = Vec::sub(x, Vec::mul(fx, Vec::set1(0.693359375f)));
    x = Vec::sub(x, Vec::mul(fx, Vec::set1(-2.12194440e-4f)));
    const V z = Vec::mul(x, x);
    V y = Vec::set1(1.9875691500e-4f);
    y = Vec::add(Vec::mul(y, x), Vec::set1(1.3981999507e-3f));
    y = Vec::add(Vec::mul(y, x), Vec::set1(8.3334519073e-3f));
    y = Vec::add(Vec::mul(y, x), Vec::set1(4.1665795894e-2f));
    y = Vec::add(Vec::mul(y, x), Vec::set1(1.6666665459e-1f));
    y = Vec::add(Vec::mul(y, x), Vec::set1(5.0000001201e-1f));
    y = Vec::add(Vec::add(Vec::mul(y, z), x), Vec::set1(1.0f));
    return Vec::mul(y, Vec::pow2(n));
}

// tanh to float rounding accuracy (Cephes tanhf: odd polynomial below 0.625, 1 - 2/(e^2x + 1) above)
template <class Vec>
static inline typename Vec::V tanhV(typename Vec::V x) noexcept
{
    using V = typename Vec::V;
    const V signMask = Vec::set1(-0.0f);
    const V ax = Vec::andnot(signMask, x);
    const V sign = Vec::and_(signMask, x);
    const V z = Vec::mul(x, x);
    V p = Vec::set1(-5.70498872745e-3f);
    p = Vec::add(Vec::mul(p, z), Vec::set1(2.06390887954e-2f));
    p = Vec::add(Vec::mul(p, z), Vec::set1(-5.37397155531e-2f));
    p = Vec::add(Vec::mul(p, z), Vec::set1(1.33314422036e-1f));
    p = Vec::add(Vec::mul(p, z), Vec::set1(-3.33332819422e-1f));
    const V small = Vec::add(x, Vec::mul(Vec::mul(x, z), p));
    const V a2 = Vec::mul(Vec::min(ax, Vec::set1(10.0f)), Vec::set1(2.0f));
    const V e = expV<Vec>(a2);
    V big = Vec::sub(Vec::set1(1.0f), Vec::div(Vec::set1(2.0f), Vec::add(e, Vec::set1(1.0f))));
    big = Vec::or_(big, sign);
    const V m = Vec::less(ax, Vec::set1(0.625f));
    return Vec::or_(Vec::and_(m, small), Vec::andnot(m, big));
}

// M consecutive samples through one layer array (NV registers hold its channels).
//   layerIn[m] : what the array gets for sample m (the network's input sample, or the array before's output)
//   headIn     : the array before's head output, or nullptr for the first array
//   xIn[m]     : the network's input sample (the condition every layer mixes in)
//   hOut[m]    : the array's output;  headOut[m] : its head output
template <class Vec, int NV, int M>
static inline void runArray(const ArrayRef& F, float (*layerIn)[kMaxCh], float (*headIn)[kMaxCh], const float* xIn,
                            float (*hOut)[kMaxCh], float (*headOut)[kMaxCh]) noexcept
{
    using V = typename Vec::V;
    constexpr int W = Vec::W;
    const int C = F.c, K = F.k, CP = F.cp;
    V h[M][NV], head[M][NV], vx[M];
    for (int m = 0; m < M; ++m)
        for (int v = 0; v < NV; ++v) h[m][v] = Vec::zero();
    {
        const float* w = F.rwT;
        for (int ic = 0; ic < F.ic; ++ic)
        {
            for (int m = 0; m < M; ++m)
            {
                const V sc = Vec::set1(layerIn[m][ic]);
                for (int v = 0; v < NV; ++v) h[m][v] = Vec::fmadd(Vec::load(w + W * v), sc, h[m][v]);
            }
            w += CP;
        }
    }
    for (int m = 0; m < M; ++m)
    {
        for (int v = 0; v < NV; ++v) head[m][v] = headIn != nullptr ? Vec::load(headIn[m] + W * v) : Vec::zero();
        vx[m] = Vec::set1(xIn[m]);
    }

    for (int l = 0; l < F.numLayers; ++l)
    {
        const LayerRef& ly = F.layers[l];
        // the layer's input goes into its ring for all M samples, then each sample's K taps are looked up
        const float* taps[M][8];
        int pos = *ly.writePos;
        for (int m = 0; m < M; ++m)
        {
            float* slot = ly.ring + pos * CP;
            for (int v = 0; v < NV; ++v) Vec::store(slot + W * v, h[m][v]);
            for (int ki = 0; ki < K; ++ki)
            {
                int q = pos - (K - 1 - ki) * ly.dilation;
                if (q < 0) q += ly.ringLen;
                taps[m][ki] = ly.ring + q * CP;
            }
            pos = (pos + 1 < ly.ringLen) ? (pos + 1) : 0;
        }
        *ly.writePos = pos;

        // dilated convolution: bias + mix * x + sum over input channel, tap
        // For wide networks (NV >= 5, e.g. 40-64 ch) with M > 1, tile output channels 2 registers at a time
        // so all 2*M accumulators stay in YMM registers with zero spills while reusing every weight across M samples.
        alignas(32) float act[M][kMaxCh];
        if constexpr (M > 1 && NV >= 5)
        {
            for (int v0 = 0; v0 < NV; v0 += 2)
            {
                const bool has2 = (v0 + 1) < NV;
                V z0[M], z1[M];
                for (int m = 0; m < M; ++m)
                {
                    z0[m] = Vec::add(Vec::load(ly.bias + W * v0), Vec::mul(Vec::load(ly.mix + W * v0), vx[m]));
                    if (has2) z1[m] = Vec::add(Vec::load(ly.bias + W * (v0 + 1)), Vec::mul(Vec::load(ly.mix + W * (v0 + 1)), vx[m]));
                }
                const float* w = ly.wT + W * v0;
                for (int ic = 0; ic < C; ++ic)
                {
                    for (int ki = 0; ki < K; ++ki)
                    {
                        const V w0 = Vec::load(w);
                        const V w1 = has2 ? Vec::load(w + W) : Vec::zero();
                        for (int m = 0; m < M; ++m)
                        {
                            const V sc = Vec::set1(taps[m][ki][ic]);
                            z0[m] = Vec::fmadd(w0, sc, z0[m]);
                            if (has2) z1[m] = Vec::fmadd(w1, sc, z1[m]);
                        }
                        w += CP;
                    }
                }
                for (int m = 0; m < M; ++m)
                {
                    const V t0 = tanhV<Vec>(z0[m]);
                    head[m][v0] = Vec::add(head[m][v0], t0);
                    Vec::store(act[m] + W * v0, t0);
                    if (has2)
                    {
                        const V t1 = tanhV<Vec>(z1[m]);
                        head[m][v0 + 1] = Vec::add(head[m][v0 + 1], t1);
                        Vec::store(act[m] + W * (v0 + 1), t1);
                    }
                }
            }
            for (int v0 = 0; v0 < NV; v0 += 2)
            {
                const bool has2 = (v0 + 1) < NV;
                V r0[M], r1[M];
                for (int m = 0; m < M; ++m)
                {
                    r0[m] = Vec::load(ly.b1 + W * v0);
                    if (has2) r1[m] = Vec::load(ly.b1 + W * (v0 + 1));
                }
                const float* w1 = ly.w1T + W * v0;
                for (int ic = 0; ic < C; ++ic)
                {
                    const V ww0 = Vec::load(w1);
                    const V ww1 = has2 ? Vec::load(w1 + W) : Vec::zero();
                    for (int m = 0; m < M; ++m)
                    {
                        const V sc = Vec::set1(act[m][ic]);
                        r0[m] = Vec::fmadd(ww0, sc, r0[m]);
                        if (has2) r1[m] = Vec::fmadd(ww1, sc, r1[m]);
                    }
                    w1 += CP;
                }
                for (int m = 0; m < M; ++m)
                {
                    h[m][v0] = Vec::add(h[m][v0], r0[m]);
                    if (has2) h[m][v0 + 1] = Vec::add(h[m][v0 + 1], r1[m]);
                }
            }
        }
        else
        {
            V z[M][NV];
            for (int m = 0; m < M; ++m)
                for (int v = 0; v < NV; ++v) z[m][v] = Vec::add(Vec::load(ly.bias + W * v), Vec::mul(Vec::load(ly.mix + W * v), vx[m]));
            const float* w = ly.wT;
            for (int ic = 0; ic < C; ++ic)
            {
                for (int ki = 0; ki < K; ++ki)
                {
                    for (int m = 0; m < M; ++m)
                    {
                        const V sc = Vec::set1(taps[m][ki][ic]);
                        for (int v = 0; v < NV; ++v) z[m][v] = Vec::fmadd(Vec::load(w + W * v), sc, z[m][v]);
                    }
                    w += CP;
                }
            }

            for (int m = 0; m < M; ++m)
                for (int v = 0; v < NV; ++v)
                {
                    const V t = tanhV<Vec>(z[m][v]);
                    head[m][v] = Vec::add(head[m][v], t);
                    Vec::store(act[m] + W * v, t);
                }
            V r[M][NV];
            for (int m = 0; m < M; ++m)
                for (int v = 0; v < NV; ++v) r[m][v] = Vec::load(ly.b1 + W * v);
            const float* w1 = ly.w1T;
            for (int ic = 0; ic < C; ++ic)
            {
                for (int m = 0; m < M; ++m)
                {
                    const V sc = Vec::set1(act[m][ic]);
                    for (int v = 0; v < NV; ++v) r[m][v] = Vec::fmadd(Vec::load(w1 + W * v), sc, r[m][v]);
                }
                w1 += CP;
            }
            for (int m = 0; m < M; ++m)
                for (int v = 0; v < NV; ++v) h[m][v] = Vec::add(h[m][v], r[m][v]);
        }
    }

    // head rechannel: bias + sum over channel (one output after the other; it is a small part of the work)
    for (int m = 0; m < M; ++m)
    {
        alignas(32) float hd[kMaxCh];
        for (int v = 0; v < NV; ++v) { Vec::store(hd + W * v, head[m][v]); Vec::store(hOut[m] + W * v, h[m][v]); }
        for (int oh = 0; oh < F.hs; ++oh)
        {
            float o = F.hb[oh];
            for (int c = 0; c < C; ++c) o = o + F.hwT[c * F.hs + oh] * hd[c];
            headOut[m][oh] = o;
        }
    }
}

// `count` samples through one array: as many together as keep the running sums in the processor's 16 registers
template <class Vec, int NV, int M>
static inline void runArraySteps(const ArrayRef& F, float (*layerIn)[kMaxCh], float (*headIn)[kMaxCh], const float* xIn,
                                 float (*hOut)[kMaxCh], float (*headOut)[kMaxCh], int count) noexcept
{
    int b = 0;
    for (; b + M <= count; b += M)
        runArray<Vec, NV, M>(F, layerIn + b, headIn != nullptr ? headIn + b : nullptr, xIn + b, hOut + b, headOut + b);
    for (; b < count; ++b)
        runArray<Vec, NV, 1>(F, layerIn + b, headIn != nullptr ? headIn + b : nullptr, xIn + b, hOut + b, headOut + b);
}

// `count` (1..kGroup) consecutive samples through the whole network; x is the network's input, y its output
template <class Vec>
static inline void runGroup(const ArrayRef* arrays, int numArrays, const float* x, float* y, int count, float headScale) noexcept
{
    alignas(32) float bufA[kGroup][kMaxCh] = {}, bufB[kGroup][kMaxCh] = {}, headA[kGroup][kMaxCh] = {}, headB[kGroup][kMaxCh] = {};
    float (*layerIn)[kMaxCh] = bufA; float (*hOut)[kMaxCh] = bufB;
    float (*headIn)[kMaxCh] = headA; float (*headOut)[kMaxCh] = headB;
    for (int m = 0; m < count; ++m) layerIn[m][0] = x[m];
    for (int a = 0; a < numArrays; ++a)
    {
        const ArrayRef& F = arrays[a];
        float (*hi)[kMaxCh] = a > 0 ? headIn : nullptr;
        switch (F.cp / Vec::W)
        {
            case 1:  runArraySteps<Vec, 1, 8>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 2:  runArraySteps<Vec, 2, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 3:  runArraySteps<Vec, 3, 2>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 4:  runArraySteps<Vec, 4, 2>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 5:  runArraySteps<Vec, 5, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 6:  runArraySteps<Vec, 6, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 7:  runArraySteps<Vec, 7, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 8:  runArraySteps<Vec, 8, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 9:  runArraySteps<Vec, 9, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 10: runArraySteps<Vec, 10, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 11: runArraySteps<Vec, 11, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 12: runArraySteps<Vec, 12, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 13: runArraySteps<Vec, 13, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 14: runArraySteps<Vec, 14, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            case 15: runArraySteps<Vec, 15, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
            default: runArraySteps<Vec, 16, 4>(F, layerIn, hi, x, hOut, headOut, count); break;
        }
        float (*t)[kMaxCh] = layerIn; layerIn = hOut; hOut = t;
        t = headIn; headIn = headOut; headOut = t;
    }
    for (int m = 0; m < count; ++m) y[m] = headIn[m][0] * headScale;
}

// The same on AVX registers (NamKernelAvx.cpp) and AVX2+FMA3 (NamKernelAvx2.cpp).
void runGroupAvx(const ArrayRef* arrays, int numArrays, const float* x, float* y, int count, float headScale) noexcept;
void runGroupAvx2(const ArrayRef* arrays, int numArrays, const float* x, float* y, int count, float headScale) noexcept;

// The cabinet filter's sum of rev[j] * win[j] over len taps (a multiple of 32) on AVX / AVX2+FMA3 registers.
float cabDotAvx(const float* rev, const float* win, int len) noexcept;
float cabDotAvx2(const float* rev, const float* win, int len) noexcept;

} // namespace tubforge::namkernel
