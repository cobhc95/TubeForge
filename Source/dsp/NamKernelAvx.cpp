// The NAM WaveNet's inner loops on AVX registers (8 channels each).  This file, and only this file, is compiled for
// AVX (CMakeLists.txt), and OfficialNamEngine calls it only on a processor that has AVX.  It includes nothing but the
// kernel and the intrinsics, so no AVX-encoded copy of a shared function can leave it.
//
// No fused multiply-add: AVX has none, and the output has to be what the SSE path gives, bit for bit.
#include <immintrin.h>
#include "NamKernel.h"

namespace tubforge::namkernel
{

namespace
{
struct VecAvx
{
    using V = __m256;
    using Vi = __m256i;
    static constexpr int W = 8;
    static inline V zero() noexcept { return _mm256_setzero_ps(); }
    static inline V load(const float* p) noexcept { return _mm256_loadu_ps(p); }
    static inline void store(float* p, V v) noexcept { _mm256_storeu_ps(p, v); }
    static inline V set1(float x) noexcept { return _mm256_set1_ps(x); }
    static inline V add(V a, V b) noexcept { return _mm256_add_ps(a, b); }
    static inline V sub(V a, V b) noexcept { return _mm256_sub_ps(a, b); }
    static inline V mul(V a, V b) noexcept { return _mm256_mul_ps(a, b); }
    static inline V fmadd(V a, V b, V c) noexcept { return _mm256_add_ps(_mm256_mul_ps(a, b), c); }
    static inline V div(V a, V b) noexcept { return _mm256_div_ps(a, b); }
    static inline V min(V a, V b) noexcept { return _mm256_min_ps(a, b); }
    static inline V and_(V a, V b) noexcept { return _mm256_and_ps(a, b); }
    static inline V andnot(V a, V b) noexcept { return _mm256_andnot_ps(a, b); }
    static inline V or_(V a, V b) noexcept { return _mm256_or_ps(a, b); }
    static inline V less(V a, V b) noexcept { return _mm256_cmp_ps(a, b, _CMP_LT_OS); }       // what cmpltps does
    static inline Vi roundToInt(V a) noexcept { return _mm256_cvtps_epi32(a); }
    static inline V toFloat(Vi a) noexcept { return _mm256_cvtepi32_ps(a); }
    static inline V pow2(Vi n) noexcept                         // integer shifts on 8 values need AVX2: two halves of 4
    {
        const __m128i bias = _mm_set1_epi32(127);
        const __m128i lo = _mm_slli_epi32(_mm_add_epi32(_mm256_castsi256_si128(n), bias), 23);
        const __m128i hi = _mm_slli_epi32(_mm_add_epi32(_mm256_extractf128_si256(n, 1), bias), 23);
        return _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_castsi128_ps(lo)), _mm_castsi128_ps(hi), 1);
    }
};
} // namespace

void runGroupAvx(const ArrayRef* arrays, int numArrays, const float* x, float* y, int count, float headScale) noexcept
{
    runGroup<VecAvx>(arrays, numArrays, x, y, count, headScale);
}

float cabDotAvx(const float* rev, const float* win, int len) noexcept
{
    // s0 = the SSE loop's sums a0 (low half) and a1 (high half), s1 = a2 | a3, s2 = a4 | a5, s3 = a6 | a7
    __m256 s0 = _mm256_setzero_ps(), s1 = s0, s2 = s0, s3 = s0;
    for (int j = 0; j < len; j += 32)
    {
        s0 = _mm256_add_ps(s0, _mm256_mul_ps(_mm256_loadu_ps(rev + j), _mm256_loadu_ps(win + j)));
        s1 = _mm256_add_ps(s1, _mm256_mul_ps(_mm256_loadu_ps(rev + j + 8), _mm256_loadu_ps(win + j + 8)));
        s2 = _mm256_add_ps(s2, _mm256_mul_ps(_mm256_loadu_ps(rev + j + 16), _mm256_loadu_ps(win + j + 16)));
        s3 = _mm256_add_ps(s3, _mm256_mul_ps(_mm256_loadu_ps(rev + j + 24), _mm256_loadu_ps(win + j + 24)));
    }
    const __m128 a01 = _mm_add_ps(_mm256_castps256_ps128(s0), _mm256_extractf128_ps(s0, 1));
    const __m128 a23 = _mm_add_ps(_mm256_castps256_ps128(s1), _mm256_extractf128_ps(s1, 1));
    const __m128 a45 = _mm_add_ps(_mm256_castps256_ps128(s2), _mm256_extractf128_ps(s2, 1));
    const __m128 a67 = _mm_add_ps(_mm256_castps256_ps128(s3), _mm256_extractf128_ps(s3, 1));
    const __m128 s4 = _mm_add_ps(_mm_add_ps(a01, a23), _mm_add_ps(a45, a67));
    alignas(16) float part[4];
    _mm_store_ps(part, s4);
    return (part[0] + part[1]) + (part[2] + part[3]);
}

} // namespace tubforge::namkernel
