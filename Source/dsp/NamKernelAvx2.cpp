// AVX2 + FMA3 fast path for the NAM WaveNet and 2048-tap FIR cabinet convolver (8 channels per register,
// single-instruction fused multiply-add). Compiled with /arch:AVX2 (-mavx2 -mfma) and only called after
// runtime CPUID AVX2 + FMA + OS-XSAVE verification in OfficialNamEngine.h.
#include <immintrin.h>
#include "NamKernel.h"

namespace tubforge::namkernel
{

namespace
{
struct VecAvx2Fma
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
    static inline V fmadd(V a, V b, V c) noexcept { return _mm256_fmadd_ps(a, b, c); }
    static inline V div(V a, V b) noexcept { return _mm256_div_ps(a, b); }
    static inline V min(V a, V b) noexcept { return _mm256_min_ps(a, b); }
    static inline V and_(V a, V b) noexcept { return _mm256_and_ps(a, b); }
    static inline V andnot(V a, V b) noexcept { return _mm256_andnot_ps(a, b); }
    static inline V or_(V a, V b) noexcept { return _mm256_or_ps(a, b); }
    static inline V less(V a, V b) noexcept { return _mm256_cmp_ps(a, b, _CMP_LT_OS); }
    static inline Vi roundToInt(V a) noexcept { return _mm256_cvtps_epi32(a); }
    static inline V toFloat(Vi a) noexcept { return _mm256_cvtepi32_ps(a); }
    static inline V pow2(Vi n) noexcept
    {
        return _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_add_epi32(n, _mm256_set1_epi32(127)), 23));
    }
};
} // namespace

void runGroupAvx2(const ArrayRef* arrays, int numArrays, const float* x, float* y, int count, float headScale) noexcept
{
    runGroup<VecAvx2Fma>(arrays, numArrays, x, y, count, headScale);
}

float cabDotAvx2(const float* rev, const float* win, int len) noexcept
{
    __m256 s0 = _mm256_setzero_ps(), s1 = s0, s2 = s0, s3 = s0;
    for (int j = 0; j < len; j += 32)
    {
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(rev + j), _mm256_loadu_ps(win + j), s0);
        s1 = _mm256_fmadd_ps(_mm256_loadu_ps(rev + j + 8), _mm256_loadu_ps(win + j + 8), s1);
        s2 = _mm256_fmadd_ps(_mm256_loadu_ps(rev + j + 16), _mm256_loadu_ps(win + j + 16), s2);
        s3 = _mm256_fmadd_ps(_mm256_loadu_ps(rev + j + 24), _mm256_loadu_ps(win + j + 24), s3);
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
