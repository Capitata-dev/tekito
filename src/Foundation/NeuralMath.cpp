#include "Foundation/NeuralMath.h"

#include "Foundation/Utf8.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <intrin.h>
#else
#include <cpuid.h>
#include <unicode/normalizer2.h>
#include <unicode/unistr.h>
#endif
#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <limits>

// GCC and Clang compile intrinsics only in functions built for them (MSVC
// takes them anywhere); each kernel is its own function, so the rest stays
// plain x86-64.
#if defined(_MSC_VER)
#define TEKITO_TARGET(isa)
#else
#define TEKITO_TARGET(isa) __attribute__((target(isa)))
#endif

namespace tekito {
namespace {

#if defined(_MSC_VER)
void CpuId(int info[4], int leaf, int subleaf = 0) noexcept { __cpuidex(info, leaf, subleaf); }
unsigned long long XGetBv() noexcept { return _xgetbv(0); }
#else
void CpuId(int info[4], int leaf, int subleaf = 0) noexcept {
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(static_cast<unsigned>(leaf), static_cast<unsigned>(subleaf), a, b, c, d);
    info[0] = static_cast<int>(a);
    info[1] = static_cast<int>(b);
    info[2] = static_cast<int>(c);
    info[3] = static_cast<int>(d);
}
TEKITO_TARGET("xsave") unsigned long long XGetBv() noexcept { return _xgetbv(0); }
#endif

Simd DetectSimd() noexcept {
    int info[4]{};
    CpuId(info, 0);
    const int maxLeaf = info[0];
    if (maxLeaf < 1) return Simd::None;
    CpuId(info, 1);
    const bool ssse3 = (info[2] & (1 << 9)) != 0;
    // AVX2 and AVX-VNNI need the OS to save the YMM registers too.
    const bool osSaves = (info[2] & (1 << 27)) != 0 && (XGetBv() & 6) == 6;
    if (maxLeaf >= 7 && osSaves) {
        CpuId(info, 7, 0);
        const bool avx2 = (info[1] & (1 << 5)) != 0;
        const int maxSubleaf = info[0];
        if (avx2) {
            if (maxSubleaf >= 1) {
                CpuId(info, 7, 1);
                if ((info[0] & (1 << 4)) != 0) return Simd::AvxVnni;
            }
            return Simd::Avx2;
        }
    }
    return ssse3 ? Simd::Ssse3 : Simd::None;
}

}  // namespace

Simd CurrentSimd() noexcept {
    static const Simd simd = DetectSimd();
    return simd;
}

// The sum of exp(x[i] - shift), x[i] <= shift; eight at a time with AVX2
// (Cephes' expf: e^x = 2^n e^r, r within ln 2 / 2, by a polynomial).
namespace {

// The AVX2 part of SumExp: eight at a time, from `i` on; `i` is left where
// it stopped.
TEKITO_TARGET("avx2") float SumExpAvx2(const float* x, std::size_t n, float shift, std::size_t& i) noexcept {
    float total = 0;
    const __m256 lowest = _mm256_set1_ps(-87.0f), log2e = _mm256_set1_ps(1.44269504088896341f);
    const __m256 c1 = _mm256_set1_ps(0.693359375f), c2 = _mm256_set1_ps(-2.12194440e-4f);
    const __m256 p0 = _mm256_set1_ps(1.9875691500e-4f), p1 = _mm256_set1_ps(1.3981999507e-3f);
    const __m256 p2 = _mm256_set1_ps(8.3334519073e-3f), p3 = _mm256_set1_ps(4.1665795894e-2f);
    const __m256 p4 = _mm256_set1_ps(1.6666665459e-1f), p5 = _mm256_set1_ps(5.0000001201e-1f);
    const __m256 one = _mm256_set1_ps(1.0f), half = _mm256_set1_ps(0.5f), shiftBy = _mm256_set1_ps(shift);
    __m256 sum = _mm256_setzero_ps();
    for (; i + 8 <= n; i += 8) {
        __m256 v = _mm256_max_ps(_mm256_sub_ps(_mm256_loadu_ps(x + i), shiftBy), lowest);
        const __m256 k = _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(v, log2e), half));
        v = _mm256_sub_ps(_mm256_sub_ps(v, _mm256_mul_ps(k, c1)), _mm256_mul_ps(k, c2));
        __m256 y = _mm256_add_ps(_mm256_mul_ps(p0, v), p1);
        y = _mm256_add_ps(_mm256_mul_ps(y, v), p2);
        y = _mm256_add_ps(_mm256_mul_ps(y, v), p3);
        y = _mm256_add_ps(_mm256_mul_ps(y, v), p4);
        y = _mm256_add_ps(_mm256_mul_ps(y, v), p5);
        y = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(_mm256_mul_ps(y, v), v), v), one);
        const __m256i exponent = _mm256_slli_epi32(_mm256_add_epi32(_mm256_cvttps_epi32(k), _mm256_set1_epi32(127)), 23);
        sum = _mm256_add_ps(sum, _mm256_mul_ps(y, _mm256_castsi256_ps(exponent)));
    }
    alignas(32) float lanes[8];
    _mm256_store_ps(lanes, sum);
    for (const float lane : lanes) total += lane;
    return total;
}

}  // namespace

float SumExp(const float* x, std::size_t n, float shift) noexcept {
    std::size_t i = 0;
    float total = 0;
    if (CurrentSimd() >= Simd::Avx2) total = SumExpAvx2(x, n, shift, i);
    for (; i < n; ++i) total += std::exp(x[i] - shift);
    return total;
}

// Each of `rows` rows of `matrix` (n int8 each) dotted with `vector`, into
// `out`. n is a multiple of 16; |values| <= 127, so a pair of products
// fits in int16. maddubs multiplies unsigned by signed: |vector| by each
// row with the vector's signs.
namespace {

TEKITO_TARGET("avx2")
std::int32_t HorizontalSum256(__m256i sum) noexcept {
    __m128i half = _mm_add_epi32(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1));
    half = _mm_add_epi32(half, _mm_shuffle_epi32(half, _MM_SHUFFLE(1, 0, 3, 2)));
    half = _mm_add_epi32(half, _mm_shuffle_epi32(half, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(half);
}

TEKITO_TARGET("avx2")
float HorizontalSumPs256(__m256 sum) noexcept {
    __m128 half = _mm_add_ps(_mm256_castps256_ps128(sum), _mm256_extractf128_ps(sum, 1));
    half = _mm_add_ps(half, _mm_movehl_ps(half, half));
    half = _mm_add_ss(half, _mm_shuffle_ps(half, half, 1));
    return _mm_cvtss_f32(half);
}

TEKITO_TARGET("avx2")
void DotRowsAvx2(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vector,
                 std::int32_t* out) noexcept {
    const __m256i ones = _mm256_set1_epi16(1);
    std::size_t r = 0;
    for (; r + 4 <= rows; r += 4) {
        const std::int8_t* row0 = matrix + r * n;
        const std::int8_t* row1 = row0 + n;
        const std::int8_t* row2 = row1 + n;
        const std::int8_t* row3 = row2 + n;
        __m256i sum0 = _mm256_setzero_si256();
        __m256i sum1 = _mm256_setzero_si256();
        __m256i sum2 = _mm256_setzero_si256();
        __m256i sum3 = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(vector + i));
            const __m256i av = _mm256_abs_epi8(v);
            const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
            const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
            const __m256i w2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i));
            const __m256i w3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row3 + i));
            sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_maddubs_epi16(av, _mm256_sign_epi8(w0, v)), ones));
            sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_maddubs_epi16(av, _mm256_sign_epi8(w1, v)), ones));
            sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_maddubs_epi16(av, _mm256_sign_epi8(w2, v)), ones));
            sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_maddubs_epi16(av, _mm256_sign_epi8(w3, v)), ones));
        }
        out[r] = HorizontalSum256(sum0);
        out[r + 1] = HorizontalSum256(sum1);
        out[r + 2] = HorizontalSum256(sum2);
        out[r + 3] = HorizontalSum256(sum3);
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i sum = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(vector + i));
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            const __m256i pairs = _mm256_maddubs_epi16(_mm256_abs_epi8(v), _mm256_sign_epi8(w, v));
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(pairs, ones));
        }
        out[r] = HorizontalSum256(sum);
    }
}

TEKITO_TARGET("avx2")
void DotRowsBatch8Avx2(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* v0,
                       const std::int8_t* v1, const std::int8_t* v2, const std::int8_t* v3, const std::int8_t* v4,
                       const std::int8_t* v5, const std::int8_t* v6, const std::int8_t* v7, std::int32_t* o0,
                       std::int32_t* o1, std::int32_t* o2, std::int32_t* o3, std::int32_t* o4, std::int32_t* o5,
                       std::int32_t* o6, std::int32_t* o7) noexcept {
    const __m256i ones = _mm256_set1_epi16(1);
    for (std::size_t r = 0; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
        __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();
        __m256i s4 = _mm256_setzero_si256(), s5 = _mm256_setzero_si256();
        __m256i s6 = _mm256_setzero_si256(), s7 = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            const __m256i aw = _mm256_abs_epi8(w);
            const __m256i x0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i));
            s0 = _mm256_add_epi32(s0, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x0, w)), ones));
            const __m256i x1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i));
            s1 = _mm256_add_epi32(s1, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x1, w)), ones));
            const __m256i x2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v2 + i));
            s2 = _mm256_add_epi32(s2, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x2, w)), ones));
            const __m256i x3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v3 + i));
            s3 = _mm256_add_epi32(s3, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x3, w)), ones));
            const __m256i x4 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v4 + i));
            s4 = _mm256_add_epi32(s4, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x4, w)), ones));
            const __m256i x5 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v5 + i));
            s5 = _mm256_add_epi32(s5, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x5, w)), ones));
            const __m256i x6 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v6 + i));
            s6 = _mm256_add_epi32(s6, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x6, w)), ones));
            const __m256i x7 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v7 + i));
            s7 = _mm256_add_epi32(s7, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x7, w)), ones));
        }
        o0[r] = HorizontalSum256(s0);
        o1[r] = HorizontalSum256(s1);
        o2[r] = HorizontalSum256(s2);
        o3[r] = HorizontalSum256(s3);
        o4[r] = HorizontalSum256(s4);
        o5[r] = HorizontalSum256(s5);
        o6[r] = HorizontalSum256(s6);
        o7[r] = HorizontalSum256(s7);
    }
}

TEKITO_TARGET("avx2")
void DotRowsBatch4Avx2(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* v0,
                       const std::int8_t* v1, const std::int8_t* v2, const std::int8_t* v3, std::int32_t* o0,
                       std::int32_t* o1, std::int32_t* o2, std::int32_t* o3) noexcept {
    const __m256i ones = _mm256_set1_epi16(1);
    std::size_t r = 0;
    for (; r + 2 <= rows; r += 2) {
        const std::int8_t* row0 = matrix + r * n;
        const std::int8_t* row1 = row0 + n;
        __m256i s00 = _mm256_setzero_si256(), s01 = _mm256_setzero_si256();
        __m256i s02 = _mm256_setzero_si256(), s03 = _mm256_setzero_si256();
        __m256i s10 = _mm256_setzero_si256(), s11 = _mm256_setzero_si256();
        __m256i s12 = _mm256_setzero_si256(), s13 = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
            const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
            const __m256i aw0 = _mm256_abs_epi8(w0);
            const __m256i aw1 = _mm256_abs_epi8(w1);
            const __m256i x0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i));
            s00 = _mm256_add_epi32(s00, _mm256_madd_epi16(_mm256_maddubs_epi16(aw0, _mm256_sign_epi8(x0, w0)), ones));
            s10 = _mm256_add_epi32(s10, _mm256_madd_epi16(_mm256_maddubs_epi16(aw1, _mm256_sign_epi8(x0, w1)), ones));
            const __m256i x1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i));
            s01 = _mm256_add_epi32(s01, _mm256_madd_epi16(_mm256_maddubs_epi16(aw0, _mm256_sign_epi8(x1, w0)), ones));
            s11 = _mm256_add_epi32(s11, _mm256_madd_epi16(_mm256_maddubs_epi16(aw1, _mm256_sign_epi8(x1, w1)), ones));
            const __m256i x2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v2 + i));
            s02 = _mm256_add_epi32(s02, _mm256_madd_epi16(_mm256_maddubs_epi16(aw0, _mm256_sign_epi8(x2, w0)), ones));
            s12 = _mm256_add_epi32(s12, _mm256_madd_epi16(_mm256_maddubs_epi16(aw1, _mm256_sign_epi8(x2, w1)), ones));
            const __m256i x3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v3 + i));
            s03 = _mm256_add_epi32(s03, _mm256_madd_epi16(_mm256_maddubs_epi16(aw0, _mm256_sign_epi8(x3, w0)), ones));
            s13 = _mm256_add_epi32(s13, _mm256_madd_epi16(_mm256_maddubs_epi16(aw1, _mm256_sign_epi8(x3, w1)), ones));
        }
        o0[r] = HorizontalSum256(s00);
        o1[r] = HorizontalSum256(s01);
        o2[r] = HorizontalSum256(s02);
        o3[r] = HorizontalSum256(s03);
        o0[r + 1] = HorizontalSum256(s10);
        o1[r + 1] = HorizontalSum256(s11);
        o2[r + 1] = HorizontalSum256(s12);
        o3[r + 1] = HorizontalSum256(s13);
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
        __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            const __m256i aw = _mm256_abs_epi8(w);
            const __m256i x0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i));
            const __m256i x1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i));
            const __m256i x2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v2 + i));
            const __m256i x3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v3 + i));
            s0 = _mm256_add_epi32(s0, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x0, w)), ones));
            s1 = _mm256_add_epi32(s1, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x1, w)), ones));
            s2 = _mm256_add_epi32(s2, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x2, w)), ones));
            s3 = _mm256_add_epi32(s3, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x3, w)), ones));
        }
        o0[r] = HorizontalSum256(s0);
        o1[r] = HorizontalSum256(s1);
        o2[r] = HorizontalSum256(s2);
        o3[r] = HorizontalSum256(s3);
    }
}

TEKITO_TARGET("avx2")
void DotRowsBatch2Avx2(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* v0,
                       const std::int8_t* v1, std::int32_t* o0, std::int32_t* o1) noexcept {
    const __m256i ones = _mm256_set1_epi16(1);
    std::size_t r = 0;
    for (; r + 4 <= rows; r += 4) {
        const std::int8_t* row0 = matrix + r * n;
        const std::int8_t* row1 = row0 + n;
        const std::int8_t* row2 = row1 + n;
        const std::int8_t* row3 = row2 + n;
        __m256i s00 = _mm256_setzero_si256(), s01 = _mm256_setzero_si256();
        __m256i s10 = _mm256_setzero_si256(), s11 = _mm256_setzero_si256();
        __m256i s20 = _mm256_setzero_si256(), s21 = _mm256_setzero_si256();
        __m256i s30 = _mm256_setzero_si256(), s31 = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i x0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i));
            const __m256i x1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i));
            const __m256i ax0 = _mm256_abs_epi8(x0);
            const __m256i ax1 = _mm256_abs_epi8(x1);
            const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
            const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
            const __m256i w2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i));
            const __m256i w3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row3 + i));
            s00 = _mm256_add_epi32(s00, _mm256_madd_epi16(_mm256_maddubs_epi16(ax0, _mm256_sign_epi8(w0, x0)), ones));
            s01 = _mm256_add_epi32(s01, _mm256_madd_epi16(_mm256_maddubs_epi16(ax1, _mm256_sign_epi8(w0, x1)), ones));
            s10 = _mm256_add_epi32(s10, _mm256_madd_epi16(_mm256_maddubs_epi16(ax0, _mm256_sign_epi8(w1, x0)), ones));
            s11 = _mm256_add_epi32(s11, _mm256_madd_epi16(_mm256_maddubs_epi16(ax1, _mm256_sign_epi8(w1, x1)), ones));
            s20 = _mm256_add_epi32(s20, _mm256_madd_epi16(_mm256_maddubs_epi16(ax0, _mm256_sign_epi8(w2, x0)), ones));
            s21 = _mm256_add_epi32(s21, _mm256_madd_epi16(_mm256_maddubs_epi16(ax1, _mm256_sign_epi8(w2, x1)), ones));
            s30 = _mm256_add_epi32(s30, _mm256_madd_epi16(_mm256_maddubs_epi16(ax0, _mm256_sign_epi8(w3, x0)), ones));
            s31 = _mm256_add_epi32(s31, _mm256_madd_epi16(_mm256_maddubs_epi16(ax1, _mm256_sign_epi8(w3, x1)), ones));
        }
        o0[r] = HorizontalSum256(s00);
        o1[r] = HorizontalSum256(s01);
        o0[r + 1] = HorizontalSum256(s10);
        o1[r + 1] = HorizontalSum256(s11);
        o0[r + 2] = HorizontalSum256(s20);
        o1[r + 2] = HorizontalSum256(s21);
        o0[r + 3] = HorizontalSum256(s30);
        o1[r + 3] = HorizontalSum256(s31);
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            const __m256i aw = _mm256_abs_epi8(w);
            const __m256i x0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i));
            const __m256i x1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i));
            s0 = _mm256_add_epi32(s0, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x0, w)), ones));
            s1 = _mm256_add_epi32(s1, _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x1, w)), ones));
        }
        o0[r] = HorizontalSum256(s0);
        o1[r] = HorizontalSum256(s1);
    }
}

TEKITO_TARGET("avx2")
void DotRowsFloatAvx2(const float* matrix, std::size_t rows, std::size_t n, const float* vector, const float* bias,
                      float* out) noexcept {
    std::size_t r = 0;
    for (; r + 4 <= rows; r += 4) {
        const float* row0 = matrix + r * n;
        const float* row1 = row0 + n;
        const float* row2 = row1 + n;
        const float* row3 = row2 + n;
        __m256 sum0 = _mm256_setzero_ps();
        __m256 sum1 = _mm256_setzero_ps();
        __m256 sum2 = _mm256_setzero_ps();
        __m256 sum3 = _mm256_setzero_ps();
        for (std::size_t i = 0; i < n; i += 8) {
            const __m256 v = _mm256_loadu_ps(vector + i);
            sum0 = _mm256_add_ps(sum0, _mm256_mul_ps(_mm256_loadu_ps(row0 + i), v));
            sum1 = _mm256_add_ps(sum1, _mm256_mul_ps(_mm256_loadu_ps(row1 + i), v));
            sum2 = _mm256_add_ps(sum2, _mm256_mul_ps(_mm256_loadu_ps(row2 + i), v));
            sum3 = _mm256_add_ps(sum3, _mm256_mul_ps(_mm256_loadu_ps(row3 + i), v));
        }
        out[r] = (bias ? bias[r] : 0.0f) + HorizontalSumPs256(sum0);
        out[r + 1] = (bias ? bias[r + 1] : 0.0f) + HorizontalSumPs256(sum1);
        out[r + 2] = (bias ? bias[r + 2] : 0.0f) + HorizontalSumPs256(sum2);
        out[r + 3] = (bias ? bias[r + 3] : 0.0f) + HorizontalSumPs256(sum3);
    }
    for (; r < rows; ++r) {
        const float* row = matrix + r * n;
        __m256 sum = _mm256_setzero_ps();
        for (std::size_t i = 0; i < n; i += 8) {
            sum = _mm256_add_ps(sum, _mm256_mul_ps(_mm256_loadu_ps(row + i), _mm256_loadu_ps(vector + i)));
        }
        out[r] = (bias ? bias[r] : 0.0f) + HorizontalSumPs256(sum);
    }
}

TEKITO_TARGET("avx2")
float ScaleAndMaxAvx2(const std::int32_t* dots, const float* scales, float scale, std::size_t n, float* out,
                      std::size_t& i) noexcept {
    const __m256 vs = _mm256_set1_ps(scale);
    __m256 vmax = _mm256_set1_ps(-3.402823466e+38f);
    for (; i + 8 <= n; i += 8) {
        const __m256 d = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        const __m256 s = _mm256_mul_ps(_mm256_loadu_ps(scales + i), vs);
        const __m256 v = _mm256_mul_ps(s, d);
        _mm256_storeu_ps(out + i, v);
        vmax = _mm256_max_ps(vmax, v);
    }
    alignas(32) float lanes[8];
    _mm256_store_ps(lanes, vmax);
    float largest = lanes[0];
    for (int k = 1; k < 8; ++k) largest = std::max(largest, lanes[k]);
    return largest;
}

TEKITO_TARGET("avx2")
float DotFloatAvx2(const float* a, const float* b, std::size_t n) noexcept {
    __m256 sum0 = _mm256_setzero_ps();
    __m256 sum1 = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        sum0 = _mm256_add_ps(sum0, _mm256_mul_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i)));
        sum1 = _mm256_add_ps(sum1, _mm256_mul_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8)));
    }
    for (; i + 8 <= n; i += 8) {
        sum0 = _mm256_add_ps(sum0, _mm256_mul_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i)));
    }
    float total = HorizontalSumPs256(_mm256_add_ps(sum0, sum1));
    for (; i < n; ++i) total += a[i] * b[i];
    return total;
}

TEKITO_TARGET("avx2")
void AddScaledFloatAvx2(float* out, const float* src, float scale, std::size_t n) noexcept {
    const __m256 vs = _mm256_set1_ps(scale);
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256 o0 = _mm256_loadu_ps(out + i);
        const __m256 o1 = _mm256_loadu_ps(out + i + 8);
        _mm256_storeu_ps(out + i, _mm256_add_ps(o0, _mm256_mul_ps(_mm256_loadu_ps(src + i), vs)));
        _mm256_storeu_ps(out + i + 8, _mm256_add_ps(o1, _mm256_mul_ps(_mm256_loadu_ps(src + i + 8), vs)));
    }
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps(out + i, _mm256_add_ps(_mm256_loadu_ps(out + i), _mm256_mul_ps(_mm256_loadu_ps(src + i), vs)));
    }
    for (; i < n; ++i) out[i] += scale * src[i];
}

TEKITO_TARGET("avx2")
void RmsNormAvx2(const float* x, const float* weight, std::size_t n, float eps, float* out) noexcept {
    __m256 sumSq = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 v = _mm256_loadu_ps(x + i);
        sumSq = _mm256_add_ps(sumSq, _mm256_mul_ps(v, v));
    }
    float totalSq = HorizontalSumPs256(sumSq);
    for (; i < n; ++i) totalSq += x[i] * x[i];
    const float inv = 1.0f / std::sqrt(totalSq / static_cast<float>(n) + eps);
    const __m256 vinv = _mm256_set1_ps(inv);
    i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 v = _mm256_mul_ps(_mm256_loadu_ps(x + i), vinv);
        _mm256_storeu_ps(out + i, _mm256_mul_ps(v, _mm256_loadu_ps(weight + i)));
    }
    for (; i < n; ++i) out[i] = x[i] * inv * weight[i];
}

TEKITO_TARGET("avx2")
float DotFloatInt8Avx2(const float* a, const std::int8_t* b, std::size_t n) noexcept {
    __m256 sum = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m128i bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(b + i));
        const __m256 bf = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(bytes));
        sum = _mm256_add_ps(sum, _mm256_mul_ps(_mm256_loadu_ps(a + i), bf));
    }
    float total = HorizontalSumPs256(sum);
    for (; i < n; ++i) total += a[i] * static_cast<float>(b[i]);
    return total;
}

TEKITO_TARGET("avx2")
float QuantizeAvx2(const float* values, std::size_t n, std::int8_t* out) noexcept {
    const __m256 signMask = _mm256_set1_ps(-0.0f);
    __m256 vmax = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 v = _mm256_andnot_ps(signMask, _mm256_loadu_ps(values + i));
        vmax = _mm256_max_ps(vmax, v);
    }
    alignas(32) float lanes[8];
    _mm256_store_ps(lanes, vmax);
    float largest = 0.0f;
    for (const float lane : lanes) largest = std::max(largest, lane);
    for (; i < n; ++i) largest = std::max(largest, std::abs(values[i]));
    if (largest == 0.0f) {
        std::fill(out, out + n, std::int8_t{0});
        return 1.0f;
    }
    const float scale = largest / 127.0f;
    const float inv = 127.0f / largest;
    const __m256 vinv = _mm256_set1_ps(inv);
    const __m256i vlo = _mm256_set1_epi32(-127);
    const __m256i vhi = _mm256_set1_epi32(127);
    i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256i q0 = _mm256_max_epi32(vlo, _mm256_min_epi32(vhi, _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_loadu_ps(values + i), vinv))));
        const __m256i q1 = _mm256_max_epi32(vlo, _mm256_min_epi32(vhi, _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_loadu_ps(values + i + 8), vinv))));
        const __m128i p0 = _mm_packs_epi32(_mm256_castsi256_si128(q0), _mm256_extracti128_si256(q0, 1));
        const __m128i p1 = _mm_packs_epi32(_mm256_castsi256_si128(q1), _mm256_extracti128_si256(q1, 1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_packs_epi16(p0, p1));
    }
    for (; i < n; ++i) {
        out[i] = static_cast<std::int8_t>(std::clamp(std::lround(values[i] * inv), -127L, 127L));
    }
    return scale;
}

// AVX-VNNI (VEX-encoded vpdpbusd) int8 dot-product kernels: shifting each
// signed input vector x -> u = x ^ 0x80 (= x + 128 in [0, 255]) computes
// sum(u_i * w_i) = sum(x_i * w_i) + 128 * sum(w_i) in one vpdpbusd per 32
// elements, sharing the single row-sum sum(w_i) across all batch vectors.
TEKITO_TARGET("avx2,avxvnni")
void DotRowsVnni(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vector,
                 std::int32_t* out) noexcept {
    const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
    const __m256i ones = _mm256_set1_epi8(1);
    std::size_t r = 0;
    for (; r + 4 <= rows; r += 4) {
        const std::int8_t* row0 = matrix + r * n;
        const std::int8_t* row1 = row0 + n;
        const std::int8_t* row2 = row1 + n;
        const std::int8_t* row3 = row2 + n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
        __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();
        __m256i w0s = _mm256_setzero_si256(), w1s = _mm256_setzero_si256();
        __m256i w2s = _mm256_setzero_si256(), w3s = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i u = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(vector + i)), signFlip);
            const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
            const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
            const __m256i w2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i));
            const __m256i w3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row3 + i));
            s0 = _mm256_dpbusd_avx_epi32(s0, u, w0);
            w0s = _mm256_dpbusd_avx_epi32(w0s, ones, w0);
            s1 = _mm256_dpbusd_avx_epi32(s1, u, w1);
            w1s = _mm256_dpbusd_avx_epi32(w1s, ones, w1);
            s2 = _mm256_dpbusd_avx_epi32(s2, u, w2);
            w2s = _mm256_dpbusd_avx_epi32(w2s, ones, w2);
            s3 = _mm256_dpbusd_avx_epi32(s3, u, w3);
            w3s = _mm256_dpbusd_avx_epi32(w3s, ones, w3);
        }
        out[r] = HorizontalSum256(s0) - (HorizontalSum256(w0s) * 128);
        out[r + 1] = HorizontalSum256(s1) - (HorizontalSum256(w1s) * 128);
        out[r + 2] = HorizontalSum256(s2) - (HorizontalSum256(w2s) * 128);
        out[r + 3] = HorizontalSum256(s3) - (HorizontalSum256(w3s) * 128);
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s = _mm256_setzero_si256(), ws = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i u = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(vector + i)), signFlip);
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            s = _mm256_dpbusd_avx_epi32(s, u, w);
            ws = _mm256_dpbusd_avx_epi32(ws, ones, w);
        }
        out[r] = HorizontalSum256(s) - (HorizontalSum256(ws) * 128);
    }
}

TEKITO_TARGET("avx2,avxvnni")
void DotRowsBatch8Vnni(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* v0,
                       const std::int8_t* v1, const std::int8_t* v2, const std::int8_t* v3, const std::int8_t* v4,
                       const std::int8_t* v5, const std::int8_t* v6, const std::int8_t* v7, std::int32_t* o0,
                       std::int32_t* o1, std::int32_t* o2, std::int32_t* o3, std::int32_t* o4, std::int32_t* o5,
                       std::int32_t* o6, std::int32_t* o7) noexcept {
    const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
    const __m256i ones = _mm256_set1_epi8(1);
    for (std::size_t r = 0; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
        __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();
        __m256i s4 = _mm256_setzero_si256(), s5 = _mm256_setzero_si256();
        __m256i s6 = _mm256_setzero_si256(), s7 = _mm256_setzero_si256();
        __m256i ws = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            ws = _mm256_dpbusd_avx_epi32(ws, ones, w);
            s0 = _mm256_dpbusd_avx_epi32(s0, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i)), signFlip), w);
            s1 = _mm256_dpbusd_avx_epi32(s1, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i)), signFlip), w);
            s2 = _mm256_dpbusd_avx_epi32(s2, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v2 + i)), signFlip), w);
            s3 = _mm256_dpbusd_avx_epi32(s3, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v3 + i)), signFlip), w);
            s4 = _mm256_dpbusd_avx_epi32(s4, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v4 + i)), signFlip), w);
            s5 = _mm256_dpbusd_avx_epi32(s5, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v5 + i)), signFlip), w);
            s6 = _mm256_dpbusd_avx_epi32(s6, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v6 + i)), signFlip), w);
            s7 = _mm256_dpbusd_avx_epi32(s7, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v7 + i)), signFlip), w);
        }
        const std::int32_t bias = HorizontalSum256(ws) * 128;
        o0[r] = HorizontalSum256(s0) - bias;
        o1[r] = HorizontalSum256(s1) - bias;
        o2[r] = HorizontalSum256(s2) - bias;
        o3[r] = HorizontalSum256(s3) - bias;
        o4[r] = HorizontalSum256(s4) - bias;
        o5[r] = HorizontalSum256(s5) - bias;
        o6[r] = HorizontalSum256(s6) - bias;
        o7[r] = HorizontalSum256(s7) - bias;
    }
}

TEKITO_TARGET("avx2,avxvnni")
void DotRowsBatch4Vnni(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* v0,
                       const std::int8_t* v1, const std::int8_t* v2, const std::int8_t* v3, std::int32_t* o0,
                       std::int32_t* o1, std::int32_t* o2, std::int32_t* o3) noexcept {
    const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
    const __m256i ones = _mm256_set1_epi8(1);
    std::size_t r = 0;
    for (; r + 2 <= rows; r += 2) {
        const std::int8_t* row0 = matrix + r * n;
        const std::int8_t* row1 = row0 + n;
        __m256i s00 = _mm256_setzero_si256(), s01 = _mm256_setzero_si256();
        __m256i s02 = _mm256_setzero_si256(), s03 = _mm256_setzero_si256();
        __m256i s10 = _mm256_setzero_si256(), s11 = _mm256_setzero_si256();
        __m256i s12 = _mm256_setzero_si256(), s13 = _mm256_setzero_si256();
        __m256i w0s = _mm256_setzero_si256(), w1s = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
            const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
            w0s = _mm256_dpbusd_avx_epi32(w0s, ones, w0);
            w1s = _mm256_dpbusd_avx_epi32(w1s, ones, w1);
            const __m256i u0 = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i)), signFlip);
            s00 = _mm256_dpbusd_avx_epi32(s00, u0, w0);
            s10 = _mm256_dpbusd_avx_epi32(s10, u0, w1);
            const __m256i u1 = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i)), signFlip);
            s01 = _mm256_dpbusd_avx_epi32(s01, u1, w0);
            s11 = _mm256_dpbusd_avx_epi32(s11, u1, w1);
            const __m256i u2 = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v2 + i)), signFlip);
            s02 = _mm256_dpbusd_avx_epi32(s02, u2, w0);
            s12 = _mm256_dpbusd_avx_epi32(s12, u2, w1);
            const __m256i u3 = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v3 + i)), signFlip);
            s03 = _mm256_dpbusd_avx_epi32(s03, u3, w0);
            s13 = _mm256_dpbusd_avx_epi32(s13, u3, w1);
        }
        const std::int32_t b0 = HorizontalSum256(w0s) * 128;
        const std::int32_t b1 = HorizontalSum256(w1s) * 128;
        o0[r] = HorizontalSum256(s00) - b0;
        o1[r] = HorizontalSum256(s01) - b0;
        o2[r] = HorizontalSum256(s02) - b0;
        o3[r] = HorizontalSum256(s03) - b0;
        o0[r + 1] = HorizontalSum256(s10) - b1;
        o1[r + 1] = HorizontalSum256(s11) - b1;
        o2[r + 1] = HorizontalSum256(s12) - b1;
        o3[r + 1] = HorizontalSum256(s13) - b1;
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
        __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();
        __m256i ws = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            ws = _mm256_dpbusd_avx_epi32(ws, ones, w);
            s0 = _mm256_dpbusd_avx_epi32(s0, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i)), signFlip), w);
            s1 = _mm256_dpbusd_avx_epi32(s1, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i)), signFlip), w);
            s2 = _mm256_dpbusd_avx_epi32(s2, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v2 + i)), signFlip), w);
            s3 = _mm256_dpbusd_avx_epi32(s3, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v3 + i)), signFlip), w);
        }
        const std::int32_t b = HorizontalSum256(ws) * 128;
        o0[r] = HorizontalSum256(s0) - b;
        o1[r] = HorizontalSum256(s1) - b;
        o2[r] = HorizontalSum256(s2) - b;
        o3[r] = HorizontalSum256(s3) - b;
    }
}

TEKITO_TARGET("avx2,avxvnni")
void DotRowsBatch2Vnni(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* v0,
                       const std::int8_t* v1, std::int32_t* o0, std::int32_t* o1) noexcept {
    const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
    const __m256i ones = _mm256_set1_epi8(1);
    std::size_t r = 0;
    for (; r + 4 <= rows; r += 4) {
        const std::int8_t* row0 = matrix + r * n;
        const std::int8_t* row1 = row0 + n;
        const std::int8_t* row2 = row1 + n;
        const std::int8_t* row3 = row2 + n;
        __m256i s00 = _mm256_setzero_si256(), s01 = _mm256_setzero_si256();
        __m256i s10 = _mm256_setzero_si256(), s11 = _mm256_setzero_si256();
        __m256i s20 = _mm256_setzero_si256(), s21 = _mm256_setzero_si256();
        __m256i s30 = _mm256_setzero_si256(), s31 = _mm256_setzero_si256();
        __m256i w0s = _mm256_setzero_si256(), w1s = _mm256_setzero_si256();
        __m256i w2s = _mm256_setzero_si256(), w3s = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i u0 = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i)), signFlip);
            const __m256i u1 = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i)), signFlip);
            const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
            const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
            const __m256i w2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i));
            const __m256i w3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row3 + i));
            w0s = _mm256_dpbusd_avx_epi32(w0s, ones, w0);
            w1s = _mm256_dpbusd_avx_epi32(w1s, ones, w1);
            w2s = _mm256_dpbusd_avx_epi32(w2s, ones, w2);
            w3s = _mm256_dpbusd_avx_epi32(w3s, ones, w3);
            s00 = _mm256_dpbusd_avx_epi32(s00, u0, w0);
            s01 = _mm256_dpbusd_avx_epi32(s01, u1, w0);
            s10 = _mm256_dpbusd_avx_epi32(s10, u0, w1);
            s11 = _mm256_dpbusd_avx_epi32(s11, u1, w1);
            s20 = _mm256_dpbusd_avx_epi32(s20, u0, w2);
            s21 = _mm256_dpbusd_avx_epi32(s21, u1, w2);
            s30 = _mm256_dpbusd_avx_epi32(s30, u0, w3);
            s31 = _mm256_dpbusd_avx_epi32(s31, u1, w3);
        }
        const std::int32_t b0 = HorizontalSum256(w0s) * 128;
        const std::int32_t b1 = HorizontalSum256(w1s) * 128;
        const std::int32_t b2 = HorizontalSum256(w2s) * 128;
        const std::int32_t b3 = HorizontalSum256(w3s) * 128;
        o0[r] = HorizontalSum256(s00) - b0;
        o1[r] = HorizontalSum256(s01) - b0;
        o0[r + 1] = HorizontalSum256(s10) - b1;
        o1[r + 1] = HorizontalSum256(s11) - b1;
        o0[r + 2] = HorizontalSum256(s20) - b2;
        o1[r + 2] = HorizontalSum256(s21) - b2;
        o0[r + 3] = HorizontalSum256(s30) - b3;
        o1[r + 3] = HorizontalSum256(s31) - b3;
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256(), ws = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            ws = _mm256_dpbusd_avx_epi32(ws, ones, w);
            s0 = _mm256_dpbusd_avx_epi32(s0, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v0 + i)), signFlip), w);
            s1 = _mm256_dpbusd_avx_epi32(s1, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(v1 + i)), signFlip), w);
        }
        const std::int32_t b = HorizontalSum256(ws) * 128;
        o0[r] = HorizontalSum256(s0) - b;
        o1[r] = HorizontalSum256(s1) - b;
    }
}

TEKITO_TARGET("ssse3")
void DotRowsSsse3(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vector,
                  std::int32_t* out) noexcept {
    const __m128i ones = _mm_set1_epi16(1);
    for (std::size_t r = 0; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m128i sum = _mm_setzero_si128();
        for (std::size_t i = 0; i < n; i += 16) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(vector + i));
            const __m128i w = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i));
            const __m128i pairs = _mm_maddubs_epi16(_mm_abs_epi8(v), _mm_sign_epi8(w, v));
            sum = _mm_add_epi32(sum, _mm_madd_epi16(pairs, ones));
        }
        sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, _MM_SHUFFLE(1, 0, 3, 2)));
        sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, _MM_SHUFFLE(2, 3, 0, 1)));
        out[r] = _mm_cvtsi128_si32(sum);
    }
}

}  // namespace

void DotRows(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vector,
             std::int32_t* out) noexcept {
    const Simd simd = CurrentSimd();
    if (simd == Simd::AvxVnni && n % 32 == 0) {
        DotRowsVnni(matrix, rows, n, vector, out);
        return;
    }
    if (simd >= Simd::Avx2 && n % 32 == 0) {
        DotRowsAvx2(matrix, rows, n, vector, out);
        return;
    }
    if (simd != Simd::None) {
        DotRowsSsse3(matrix, rows, n, vector, out);
        return;
    }
    for (std::size_t r = 0; r < rows; ++r) {
        std::int32_t sum = 0;
        for (std::size_t i = 0; i < n; ++i) sum += static_cast<std::int32_t>(matrix[r * n + i]) * vector[i];
        out[r] = sum;
    }
}

void DotRowsBatch(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vectors,
                  std::size_t batch, std::int32_t* out) noexcept {
    if (batch == 0) return;
    const Simd simd = CurrentSimd();
    if (simd == Simd::AvxVnni && n % 32 == 0) {
        std::size_t b = 0;
        for (; b + 8 <= batch; b += 8) {
            DotRowsBatch8Vnni(matrix, rows, n, vectors + b * n, vectors + (b + 1) * n, vectors + (b + 2) * n,
                              vectors + (b + 3) * n, vectors + (b + 4) * n, vectors + (b + 5) * n,
                              vectors + (b + 6) * n, vectors + (b + 7) * n, out + b * rows, out + (b + 1) * rows,
                              out + (b + 2) * rows, out + (b + 3) * rows, out + (b + 4) * rows, out + (b + 5) * rows,
                              out + (b + 6) * rows, out + (b + 7) * rows);
        }
        for (; b + 4 <= batch; b += 4) {
            DotRowsBatch4Vnni(matrix, rows, n, vectors + b * n, vectors + (b + 1) * n, vectors + (b + 2) * n,
                              vectors + (b + 3) * n, out + b * rows, out + (b + 1) * rows, out + (b + 2) * rows,
                              out + (b + 3) * rows);
        }
        for (; b + 2 <= batch; b += 2) {
            DotRowsBatch2Vnni(matrix, rows, n, vectors + b * n, vectors + (b + 1) * n, out + b * rows,
                              out + (b + 1) * rows);
        }
        if (b < batch) DotRowsVnni(matrix, rows, n, vectors + b * n, out + b * rows);
        return;
    }
    if (simd >= Simd::Avx2 && n % 32 == 0) {
        std::size_t b = 0;
        for (; b + 8 <= batch; b += 8) {
            DotRowsBatch8Avx2(matrix, rows, n, vectors + b * n, vectors + (b + 1) * n, vectors + (b + 2) * n,
                              vectors + (b + 3) * n, vectors + (b + 4) * n, vectors + (b + 5) * n,
                              vectors + (b + 6) * n, vectors + (b + 7) * n, out + b * rows, out + (b + 1) * rows,
                              out + (b + 2) * rows, out + (b + 3) * rows, out + (b + 4) * rows, out + (b + 5) * rows,
                              out + (b + 6) * rows, out + (b + 7) * rows);
        }
        for (; b + 4 <= batch; b += 4) {
            DotRowsBatch4Avx2(matrix, rows, n, vectors + b * n, vectors + (b + 1) * n, vectors + (b + 2) * n,
                              vectors + (b + 3) * n, out + b * rows, out + (b + 1) * rows, out + (b + 2) * rows,
                              out + (b + 3) * rows);
        }
        for (; b + 2 <= batch; b += 2) {
            DotRowsBatch2Avx2(matrix, rows, n, vectors + b * n, vectors + (b + 1) * n, out + b * rows,
                              out + (b + 1) * rows);
        }
        if (b < batch) DotRowsAvx2(matrix, rows, n, vectors + b * n, out + b * rows);
        return;
    }
    for (std::size_t b = 0; b < batch; ++b) {
        DotRows(matrix, rows, n, vectors + b * n, out + b * rows);
    }
}

void DotRowsFloat(const float* matrix, std::size_t rows, std::size_t n, const float* vector, const float* bias,
                  float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n % 8 == 0) {
        DotRowsFloatAvx2(matrix, rows, n, vector, bias, out);
        return;
    }
    for (std::size_t r = 0; r < rows; ++r) {
        const float* row = matrix + r * n;
        float sum = bias ? bias[r] : 0.0f;
        for (std::size_t i = 0; i < n; ++i) sum += row[i] * vector[i];
        out[r] = sum;
    }
}

float ScaleAndMax(const std::int32_t* dots, const float* scales, float scale, std::size_t n, float* out) noexcept {
    std::size_t i = 0;
    float largest = -std::numeric_limits<float>::infinity();
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) largest = ScaleAndMaxAvx2(dots, scales, scale, n, out, i);
    for (; i < n; ++i) {
        out[i] = scales[i] * scale * static_cast<float>(dots[i]);
        largest = std::max(largest, out[i]);
    }
    return largest;
}

float DotFloat(const float* a, const float* b, std::size_t n) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) return DotFloatAvx2(a, b, n);
    float sum = 0.0f;
    for (std::size_t i = 0; i < n; ++i) sum += a[i] * b[i];
    return sum;
}

void AddScaledFloat(float* out, const float* src, float scale, std::size_t n) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        AddScaledFloatAvx2(out, src, scale, n);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) out[i] += scale * src[i];
}

void RmsNorm(const float* x, const float* weight, std::size_t n, float eps, float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        RmsNormAvx2(x, weight, n, eps, out);
        return;
    }
    float sumSq = 0.0f;
    for (std::size_t i = 0; i < n; ++i) sumSq += x[i] * x[i];
    const float inv = 1.0f / std::sqrt(sumSq / static_cast<float>(n) + eps);
    for (std::size_t i = 0; i < n; ++i) out[i] = x[i] * inv * weight[i];
}

float DotFloatInt8(const float* a, const std::int8_t* b, std::size_t n) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) return DotFloatInt8Avx2(a, b, n);
    float sum = 0.0f;
    for (std::size_t i = 0; i < n; ++i) sum += a[i] * static_cast<float>(b[i]);
    return sum;
}

// `values` as int8 and the scale that gives them back.
float Quantize(const float* values, std::size_t n, std::int8_t* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 16) return QuantizeAvx2(values, n, out);
    float largest = 0;
    for (std::size_t i = 0; i < n; ++i) largest = std::max(largest, std::abs(values[i]));
    if (largest == 0.0f) {
        std::fill(out, out + n, std::int8_t{0});
        return 1.0f;
    }
    const float scale = largest / 127.0f;
    const float inv = 127.0f / largest;
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = static_cast<std::int8_t>(std::clamp(std::lround(values[i] * inv), -127L, 127L));
    }
    return scale;
}

float Quantize(const std::vector<float>& values, std::vector<std::int8_t>& out) {
    out.resize(values.size());
    return Quantize(values.data(), values.size(), out.data());
}

std::wstring Nfkc(std::wstring_view text) {
    std::wstring nfkc;
    if (text.empty()) return nfkc;
#if defined(_WIN32)
    int size = NormalizeString(NormalizationKC, text.data(), static_cast<int>(text.size()), nullptr, 0);
    for (int attempt = 0; attempt < 4 && size > 0; ++attempt) {
        nfkc.resize(static_cast<std::size_t>(size));
        size = NormalizeString(NormalizationKC, text.data(), static_cast<int>(text.size()), nfkc.data(), size);
        if (size > 0) {
            nfkc.resize(static_cast<std::size_t>(size));
            return nfkc;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        size = -size;
    }
    return std::wstring(text);
#else
    UErrorCode status = U_ZERO_ERROR;
    const icu::Normalizer2* normalizer = icu::Normalizer2::getNFKCInstance(status);
    if (U_FAILURE(status) || !normalizer) return std::wstring(text);
    const std::string bytes = utf8::Encode(text);
    const icu::UnicodeString normalized =
        normalizer->normalize(icu::UnicodeString::fromUTF8(icu::StringPiece(bytes.data(), static_cast<int32_t>(bytes.size()))), status);
    if (U_FAILURE(status)) return std::wstring(text);
    std::string out;
    normalized.toUTF8String(out);
    return utf8::DecodeLenient(out);
#endif
}

}  // namespace tekito
