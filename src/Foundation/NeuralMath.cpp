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
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>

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

// Fast 8-wide AVX2 expf (Cephes polynomial, max rel error < 5e-7).
TEKITO_TARGET("avx2")
inline __m256 ExpAvx2(__m256 x) noexcept {
    const __m256 lo = _mm256_set1_ps(-87.0f), hi = _mm256_set1_ps(87.0f);
    const __m256 log2e = _mm256_set1_ps(1.44269504088896341f);
    const __m256 c1 = _mm256_set1_ps(0.693359375f), c2 = _mm256_set1_ps(-2.12194440e-4f);
    const __m256 p0 = _mm256_set1_ps(1.9875691500e-4f), p1 = _mm256_set1_ps(1.3981999507e-3f);
    const __m256 p2 = _mm256_set1_ps(8.3334519073e-3f), p3 = _mm256_set1_ps(4.1665795894e-2f);
    const __m256 p4 = _mm256_set1_ps(1.6666665459e-1f), p5 = _mm256_set1_ps(5.0000001201e-1f);
    const __m256 one = _mm256_set1_ps(1.0f), half = _mm256_set1_ps(0.5f);
    __m256 v = _mm256_min_ps(_mm256_max_ps(x, lo), hi);
    const __m256 k = _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(v, log2e), half));
    v = _mm256_sub_ps(_mm256_sub_ps(v, _mm256_mul_ps(k, c1)), _mm256_mul_ps(k, c2));
    __m256 y = _mm256_add_ps(_mm256_mul_ps(p0, v), p1);
    y = _mm256_add_ps(_mm256_mul_ps(y, v), p2);
    y = _mm256_add_ps(_mm256_mul_ps(y, v), p3);
    y = _mm256_add_ps(_mm256_mul_ps(y, v), p4);
    y = _mm256_add_ps(_mm256_mul_ps(y, v), p5);
    y = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(_mm256_mul_ps(y, v), v), v), one);
    const __m256i exponent = _mm256_slli_epi32(_mm256_add_epi32(_mm256_cvttps_epi32(k), _mm256_set1_epi32(127)), 23);
    return _mm256_mul_ps(y, _mm256_castsi256_ps(exponent));
}

TEKITO_TARGET("avx2")
inline __m256 SigmoidAvx2(__m256 x) noexcept {
    const __m256 one = _mm256_set1_ps(1.0f);
    const __m256 neg = _mm256_sub_ps(_mm256_setzero_ps(), x);
    return _mm256_div_ps(one, _mm256_add_ps(one, ExpAvx2(neg)));
}

// Fast 8-wide tanh-GELU: x * sigmoid(2 * sqrt(2/pi) * x * (1 + 0.044715 * x^2)).
// Uses rcp + 1 Newton-Raphson step (~22-bit precision, ~3x throughput vs div_ps).
// Max abs error vs exact erf-GELU < 5e-4 across all real x, zero NaN/Inf.
TEKITO_TARGET("avx2")
inline __m256 GeluAvx2(__m256 x) noexcept {
    const __m256 c0 = _mm256_set1_ps(1.5957691216f);
    const __m256 c1 = _mm256_set1_ps(0.044715f);
    const __m256 one = _mm256_set1_ps(1.0f);
    const __m256 two = _mm256_set1_ps(2.0f);
    const __m256 x2 = _mm256_mul_ps(x, x);
    const __m256 inner = _mm256_mul_ps(c0, _mm256_mul_ps(x, _mm256_add_ps(one, _mm256_mul_ps(c1, x2))));
    const __m256 denom = _mm256_add_ps(one, ExpAvx2(_mm256_sub_ps(_mm256_setzero_ps(), inner)));
    const __m256 r0 = _mm256_rcp_ps(denom);
    const __m256 sig = _mm256_mul_ps(r0, _mm256_sub_ps(two, _mm256_mul_ps(denom, r0)));
    return _mm256_mul_ps(x, sig);
}

TEKITO_TARGET("avx2")
void GeGluDequantAvx2(const std::int32_t* dots, const float* wiScale, float actScale, std::size_t ffnDim,
                      float* out) noexcept {
    const __m256 vs = _mm256_set1_ps(actScale);
    std::size_t j = 0;
    for (; j + 16 <= ffnDim; j += 16) {
        const __m256 d00 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + j)));
        const __m256 d01 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + j + 8)));
        const __m256 d10 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + ffnDim + j)));
        const __m256 d11 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + ffnDim + j + 8)));
        const __m256 a0 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wiScale + j), vs), d00);
        const __m256 a1 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wiScale + j + 8), vs), d01);
        const __m256 g0 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wiScale + ffnDim + j), vs), d10);
        const __m256 g1 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wiScale + ffnDim + j + 8), vs), d11);
        _mm256_storeu_ps(out + j, _mm256_mul_ps(GeluAvx2(a0), g0));
        _mm256_storeu_ps(out + j + 8, _mm256_mul_ps(GeluAvx2(a1), g1));
    }
    for (; j + 8 <= ffnDim; j += 8) {
        const __m256 d0 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + j)));
        const __m256 d1 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + ffnDim + j)));
        const __m256 a = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wiScale + j), vs), d0);
        const __m256 g = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wiScale + ffnDim + j), vs), d1);
        _mm256_storeu_ps(out + j, _mm256_mul_ps(GeluAvx2(a), g));
    }
    for (; j < ffnDim; ++j) {
        const float a = wiScale[j] * actScale * static_cast<float>(dots[j]);
        const float g = wiScale[ffnDim + j] * actScale * static_cast<float>(dots[ffnDim + j]);
        out[j] = (0.5f * a * (1.0f + std::erff(a * 0.70710678118654752440f))) * g;
    }
}

TEKITO_TARGET("avx2")
void SwiGluDequantAvx2(const std::int32_t* dots, const float* wguScale, float actScale, std::size_t ffnDim,
                       float* out) noexcept {
    const __m256 vs = _mm256_set1_ps(actScale);
    std::size_t j = 0;
    for (; j + 8 <= ffnDim; j += 8) {
        const __m256 d0 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + j)));
        const __m256 d1 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + ffnDim + j)));
        const __m256 g = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wguScale + j), vs), d0);
        const __m256 u = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(wguScale + ffnDim + j), vs), d1);
        const __m256 silu = _mm256_mul_ps(g, SigmoidAvx2(g));
        _mm256_storeu_ps(out + j, _mm256_mul_ps(silu, u));
    }
    for (; j < ffnDim; ++j) {
        const float g = wguScale[j] * actScale * static_cast<float>(dots[j]);
        const float u = wguScale[ffnDim + j] * actScale * static_cast<float>(dots[ffnDim + j]);
        out[j] = (g * Sigmoid(g)) * u;
    }
}

TEKITO_TARGET("avx2")
void RgLruStepAvx2(const float* ra, const float* ri, const float* decayRate, const float* prevH, const float* convB,
                   const float* by, std::size_t n, float* curH, float* outY) noexcept {
    const __m256 vNeg8 = _mm256_set1_ps(-8.0f);
    const __m256 vMinExp = _mm256_set1_ps(-20.0f);
    const __m256 vMaxExp = _mm256_set1_ps(-1e-4f);
    const __m256 vZero = _mm256_setzero_ps();
    const __m256 vOne = _mm256_set1_ps(1.0f);
    const __m256 vEps = _mm256_set1_ps(1e-4f);
    std::size_t d = 0;
    for (; d + 8 <= n; d += 8) {
        const __m256 r = SigmoidAvx2(_mm256_loadu_ps(ra + d));
        const __m256 ig = SigmoidAvx2(_mm256_loadu_ps(ri + d));
        const __m256 dec = _mm256_loadu_ps(decayRate + d);
        const __m256 expArg = _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(_mm256_mul_ps(vNeg8, r), dec), vMinExp), vMaxExp);
        const __m256 a = ExpAvx2(expArg);
        const __m256 gamma = _mm256_sqrt_ps(_mm256_add_ps(_mm256_max_ps(vZero, _mm256_sub_ps(vOne, _mm256_mul_ps(a, a))), vEps));
        const __m256 hPrev = prevH ? _mm256_loadu_ps(prevH + d) : vZero;
        const __m256 cb = _mm256_loadu_ps(convB + d);
        const __m256 hNew = _mm256_add_ps(_mm256_mul_ps(a, hPrev), _mm256_mul_ps(_mm256_mul_ps(gamma, ig), cb));
        _mm256_storeu_ps(curH + d, hNew);
        const __m256 yv = _mm256_loadu_ps(by + d);
        _mm256_storeu_ps(outY + d, _mm256_mul_ps(hNew, _mm256_mul_ps(yv, SigmoidAvx2(yv))));
    }
    for (; d < n; ++d) {
        const float r = Sigmoid(ra[d]);
        const float ig = Sigmoid(ri[d]);
        const float exponent = std::clamp(-8.0f * r * decayRate[d], -20.0f, -1e-4f);
        const float a = std::exp(exponent);
        const float gamma = std::sqrt(std::max(0.0f, 1.0f - a * a) + 1e-4f);
        const float hPrev = prevH ? prevH[d] : 0.0f;
        const float hNew = a * hPrev + gamma * ig * convB[d];
        curH[d] = hNew;
        outY[d] = hNew * (by[d] * Sigmoid(by[d]));
    }
}

TEKITO_TARGET("avx2")
void DequantScaleAvx2(const std::int32_t* dots, const float* rowScales, float actScale, std::size_t n,
                      float* out) noexcept {
    const __m256 vs = _mm256_set1_ps(actScale);
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256 d0 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        const __m256 d1 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i + 8)));
        _mm256_storeu_ps(out + i, _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i), vs), d0));
        _mm256_storeu_ps(out + i + 8, _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i + 8), vs), d1));
    }
    for (; i + 8 <= n; i += 8) {
        const __m256 d = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        _mm256_storeu_ps(out + i, _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i), vs), d));
    }
    for (; i < n; ++i) out[i] = rowScales[i] * actScale * static_cast<float>(dots[i]);
}

TEKITO_TARGET("avx2")
void DequantScaleBiasAvx2(const std::int32_t* dots, const float* rowScales, const float* bias, float actScale,
                          std::size_t n, float* out) noexcept {
    const __m256 vs = _mm256_set1_ps(actScale);
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256 d0 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        const __m256 d1 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i + 8)));
        const __m256 v0 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i), vs), d0);
        const __m256 v1 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i + 8), vs), d1);
        _mm256_storeu_ps(out + i, _mm256_add_ps(v0, _mm256_loadu_ps(bias + i)));
        _mm256_storeu_ps(out + i + 8, _mm256_add_ps(v1, _mm256_loadu_ps(bias + i + 8)));
    }
    for (; i + 8 <= n; i += 8) {
        const __m256 d = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        const __m256 v = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i), vs), d);
        _mm256_storeu_ps(out + i, _mm256_add_ps(v, _mm256_loadu_ps(bias + i)));
    }
    for (; i < n; ++i) out[i] = rowScales[i] * actScale * static_cast<float>(dots[i]) + bias[i];
}

TEKITO_TARGET("avx2")
void DequantAddAvx2(const std::int32_t* dots, const float* rowScales, float actScale, std::size_t n,
                    float* out) noexcept {
    const __m256 vs = _mm256_set1_ps(actScale);
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256 d0 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        const __m256 d1 = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i + 8)));
        const __m256 v0 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i), vs), d0);
        const __m256 v1 = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i + 8), vs), d1);
        _mm256_storeu_ps(out + i, _mm256_add_ps(_mm256_loadu_ps(out + i), v0));
        _mm256_storeu_ps(out + i + 8, _mm256_add_ps(_mm256_loadu_ps(out + i + 8), v1));
    }
    for (; i + 8 <= n; i += 8) {
        const __m256 d = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(dots + i)));
        const __m256 v = _mm256_mul_ps(_mm256_mul_ps(_mm256_loadu_ps(rowScales + i), vs), d);
        _mm256_storeu_ps(out + i, _mm256_add_ps(_mm256_loadu_ps(out + i), v));
    }
    for (; i < n; ++i) out[i] += rowScales[i] * actScale * static_cast<float>(dots[i]);
}

TEKITO_TARGET("avx2")
void MulAddFloatAvx2(float* out, const float* a, const float* b, std::size_t n) noexcept {
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        _mm256_storeu_ps(out + i, _mm256_add_ps(_mm256_loadu_ps(out + i), _mm256_mul_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i))));
        _mm256_storeu_ps(out + i + 8, _mm256_add_ps(_mm256_loadu_ps(out + i + 8), _mm256_mul_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8))));
    }
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps(out + i, _mm256_add_ps(_mm256_loadu_ps(out + i), _mm256_mul_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i))));
    }
    for (; i < n; ++i) out[i] += a[i] * b[i];
}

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

namespace {
TEKITO_TARGET("avx2")
void SoftmaxInPlaceAvx2(float* x, std::size_t n, float maxVal) noexcept {
    const __m256 vMax = _mm256_set1_ps(maxVal);
    __m256 vSum = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 w = ExpAvx2(_mm256_sub_ps(_mm256_loadu_ps(x + i), vMax));
        _mm256_storeu_ps(x + i, w);
        vSum = _mm256_add_ps(vSum, w);
    }
    alignas(32) float lanes[8];
    _mm256_store_ps(lanes, vSum);
    float sumExp = 0.0f;
    for (const float lane : lanes) sumExp += lane;
    for (; i < n; ++i) {
        const float w = std::exp(x[i] - maxVal);
        x[i] = w;
        sumExp += w;
    }
    const float invSum = sumExp > 0.0f ? (1.0f / sumExp) : 0.0f;
    const __m256 vInv = _mm256_set1_ps(invSum);
    i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps(x + i, _mm256_mul_ps(_mm256_loadu_ps(x + i), vInv));
    }
    for (; i < n; ++i) x[i] *= invSum;
}
}  // namespace

void SoftmaxInPlace(float* x, std::size_t n, float maxVal) noexcept {
    if (n == 0) return;
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        SoftmaxInPlaceAvx2(x, n, maxVal);
        return;
    }
    float sumExp = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        const float w = std::exp(x[i] - maxVal);
        x[i] = w;
        sumExp += w;
    }
    const float invSum = sumExp > 0.0f ? (1.0f / sumExp) : 0.0f;
    for (std::size_t i = 0; i < n; ++i) x[i] *= invSum;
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

template <std::size_t B>
TEKITO_TARGET("avx2")
void DotRowsBatchNAvx2(const std::int8_t* matrix, std::size_t rows, std::size_t outStride, std::size_t n,
                       const std::int8_t* vectors, std::int32_t* out) noexcept {
    const __m256i ones = _mm256_set1_epi16(1);
    std::size_t r = 0;
    if constexpr (B <= 4) {
        for (; r + 2 <= rows; r += 2) {
            const std::int8_t* row0 = matrix + r * n;
            const std::int8_t* row1 = row0 + n;
            __m256i s0[B], s1[B];
            for (std::size_t k = 0; k < B; ++k) {
                s0[k] = _mm256_setzero_si256();
                s1[k] = _mm256_setzero_si256();
            }
            for (std::size_t i = 0; i < n; i += 32) {
                const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
                const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
                const __m256i aw0 = _mm256_abs_epi8(w0);
                const __m256i aw1 = _mm256_abs_epi8(w1);
                for (std::size_t k = 0; k < B; ++k) {
                    const __m256i x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(vectors + k * n + i));
                    s0[k] = _mm256_add_epi32(s0[k], _mm256_madd_epi16(_mm256_maddubs_epi16(aw0, _mm256_sign_epi8(x, w0)), ones));
                    s1[k] = _mm256_add_epi32(s1[k], _mm256_madd_epi16(_mm256_maddubs_epi16(aw1, _mm256_sign_epi8(x, w1)), ones));
                }
            }
            for (std::size_t k = 0; k < B; ++k) {
                out[k * outStride + r] = HorizontalSum256(s0[k]);
                out[k * outStride + r + 1] = HorizontalSum256(s1[k]);
            }
        }
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s[B];
        for (std::size_t k = 0; k < B; ++k) s[k] = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            const __m256i aw = _mm256_abs_epi8(w);
            for (std::size_t k = 0; k < B; ++k) {
                const __m256i x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(vectors + k * n + i));
                s[k] = _mm256_add_epi32(s[k], _mm256_madd_epi16(_mm256_maddubs_epi16(aw, _mm256_sign_epi8(x, w)), ones));
            }
        }
        for (std::size_t k = 0; k < B; ++k) out[k * outStride + r] = HorizontalSum256(s[k]);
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
void LayerNormNoBiasAvx2(const float* x, const float* weight, std::size_t n, float eps, float* out) noexcept {
    __m256 sum0 = _mm256_setzero_ps();
    __m256 sum1 = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        sum0 = _mm256_add_ps(sum0, _mm256_loadu_ps(x + i));
        sum1 = _mm256_add_ps(sum1, _mm256_loadu_ps(x + i + 8));
    }
    for (; i + 8 <= n; i += 8) sum0 = _mm256_add_ps(sum0, _mm256_loadu_ps(x + i));
    float total = HorizontalSumPs256(_mm256_add_ps(sum0, sum1));
    for (; i < n; ++i) total += x[i];
    const float mean = total / static_cast<float>(n);
    const __m256 vmean = _mm256_set1_ps(mean);

    __m256 var0 = _mm256_setzero_ps();
    __m256 var1 = _mm256_setzero_ps();
    i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256 d0 = _mm256_sub_ps(_mm256_loadu_ps(x + i), vmean);
        const __m256 d1 = _mm256_sub_ps(_mm256_loadu_ps(x + i + 8), vmean);
        var0 = _mm256_add_ps(var0, _mm256_mul_ps(d0, d0));
        var1 = _mm256_add_ps(var1, _mm256_mul_ps(d1, d1));
    }
    for (; i + 8 <= n; i += 8) {
        const __m256 d0 = _mm256_sub_ps(_mm256_loadu_ps(x + i), vmean);
        var0 = _mm256_add_ps(var0, _mm256_mul_ps(d0, d0));
    }
    float totalVar = HorizontalSumPs256(_mm256_add_ps(var0, var1));
    for (; i < n; ++i) {
        const float d = x[i] - mean;
        totalVar += d * d;
    }
    const float inv = 1.0f / std::sqrt(totalVar / static_cast<float>(n) + eps);
    const __m256 vinv = _mm256_set1_ps(inv);
    i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256 n0 = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(x + i), vmean), vinv);
        const __m256 n1 = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(x + i + 8), vmean), vinv);
        _mm256_storeu_ps(out + i, _mm256_mul_ps(n0, _mm256_loadu_ps(weight + i)));
        _mm256_storeu_ps(out + i + 8, _mm256_mul_ps(n1, _mm256_loadu_ps(weight + i + 8)));
    }
    for (; i + 8 <= n; i += 8) {
        const __m256 n0 = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(x + i), vmean), vinv);
        _mm256_storeu_ps(out + i, _mm256_mul_ps(n0, _mm256_loadu_ps(weight + i)));
    }
    for (; i < n; ++i) out[i] = (x[i] - mean) * inv * weight[i];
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

// Pre-shifts signed int8 vectors x -> u = x ^ 0x80 (= x + 128 in [0, 255])
// once per call so AVX-VNNI inner loops avoid repeating XOR on every row.
TEKITO_TARGET("avx2")
void ShiftSignXorAvx2(const std::int8_t* src, std::size_t count, std::int8_t* dst) noexcept {
    const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
    std::size_t i = 0;
    for (; i + 32 <= count; i += 32) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i),
                            _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i)), signFlip));
    }
    for (; i < count; ++i) dst[i] = static_cast<std::int8_t>(src[i] ^ static_cast<std::int8_t>(0x80));
}

// AVX-VNNI kernels taking pre-shifted unsigned bytes u = v ^ 0x80 and optional
// precomputed rowBias[r] = 128 * sum_i(matrix[r * n + i]).
TEKITO_TARGET("avx2,avxvnni")
void DotRowsVnniPre(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* uvec,
                    std::int32_t* out, const std::int32_t* rowBias) noexcept {
    const __m256i ones = _mm256_set1_epi8(1);
    std::size_t r = 0;
    if (rowBias) {
        for (; r + 4 <= rows; r += 4) {
            const std::int8_t* row0 = matrix + r * n;
            const std::int8_t* row1 = row0 + n;
            const std::int8_t* row2 = row1 + n;
            const std::int8_t* row3 = row2 + n;
            __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();
            __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();
            for (std::size_t i = 0; i < n; i += 32) {
                const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvec + i));
                s0 = _mm256_dpbusd_avx_epi32(s0, u, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i)));
                s1 = _mm256_dpbusd_avx_epi32(s1, u, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i)));
                s2 = _mm256_dpbusd_avx_epi32(s2, u, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i)));
                s3 = _mm256_dpbusd_avx_epi32(s3, u, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row3 + i)));
            }
            out[r] = HorizontalSum256(s0) - rowBias[r];
            out[r + 1] = HorizontalSum256(s1) - rowBias[r + 1];
            out[r + 2] = HorizontalSum256(s2) - rowBias[r + 2];
            out[r + 3] = HorizontalSum256(s3) - rowBias[r + 3];
        }
        for (; r < rows; ++r) {
            const std::int8_t* row = matrix + r * n;
            __m256i s = _mm256_setzero_si256();
            for (std::size_t i = 0; i < n; i += 32) {
                const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvec + i));
                s = _mm256_dpbusd_avx_epi32(s, u, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i)));
            }
            out[r] = HorizontalSum256(s) - rowBias[r];
        }
        return;
    }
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
            const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvec + i));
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
            const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvec + i));
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            s = _mm256_dpbusd_avx_epi32(s, u, w);
            ws = _mm256_dpbusd_avx_epi32(ws, ones, w);
        }
        out[r] = HorizontalSum256(s) - (HorizontalSum256(ws) * 128);
    }
}

template <std::size_t B>
TEKITO_TARGET("avx2,avxvnni")
void DotRowsBatchNVnniPre(const std::int8_t* matrix, std::size_t rows, std::size_t outStride, std::size_t n,
                          const std::int8_t* uvecs, std::int32_t* out, const std::int32_t* rowBias) noexcept {
    const __m256i ones = _mm256_set1_epi8(1);
    std::size_t r = 0;
    if (rowBias) {
        if constexpr (B <= 2) {
            for (; r + 4 <= rows; r += 4) {
                const std::int8_t* row0 = matrix + r * n;
                const std::int8_t* row1 = row0 + n;
                const std::int8_t* row2 = row1 + n;
                const std::int8_t* row3 = row2 + n;
                __m256i s0[B], s1[B], s2[B], s3[B];
                for (std::size_t k = 0; k < B; ++k) {
                    s0[k] = s1[k] = s2[k] = s3[k] = _mm256_setzero_si256();
                }
                for (std::size_t i = 0; i < n; i += 32) {
                    const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
                    const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
                    const __m256i w2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i));
                    const __m256i w3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row3 + i));
                    for (std::size_t k = 0; k < B; ++k) {
                        const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvecs + k * n + i));
                        s0[k] = _mm256_dpbusd_avx_epi32(s0[k], u, w0);
                        s1[k] = _mm256_dpbusd_avx_epi32(s1[k], u, w1);
                        s2[k] = _mm256_dpbusd_avx_epi32(s2[k], u, w2);
                        s3[k] = _mm256_dpbusd_avx_epi32(s3[k], u, w3);
                    }
                }
                const std::int32_t b0 = rowBias[r], b1 = rowBias[r + 1], b2 = rowBias[r + 2], b3 = rowBias[r + 3];
                for (std::size_t k = 0; k < B; ++k) {
                    out[k * outStride + r] = HorizontalSum256(s0[k]) - b0;
                    out[k * outStride + r + 1] = HorizontalSum256(s1[k]) - b1;
                    out[k * outStride + r + 2] = HorizontalSum256(s2[k]) - b2;
                    out[k * outStride + r + 3] = HorizontalSum256(s3[k]) - b3;
                }
            }
        } else if constexpr (B <= 4) {
            // 3 rows x B cols = up to 12 YMM accumulators + 3 weight regs + 1 u reg = 16 YMM regs
            // (zero spills; 7 loads per 12 vpdpbusd = 0.58 loads/MAC-vec vs 1.125 for 1x8).
            for (; r + 3 <= rows; r += 3) {
                const std::int8_t* row0 = matrix + r * n;
                const std::int8_t* row1 = row0 + n;
                const std::int8_t* row2 = row1 + n;
                __m256i s0[B], s1[B], s2[B];
                for (std::size_t k = 0; k < B; ++k) {
                    s0[k] = s1[k] = s2[k] = _mm256_setzero_si256();
                }
                for (std::size_t i = 0; i < n; i += 32) {
                    const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
                    const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
                    const __m256i w2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row2 + i));
                    for (std::size_t k = 0; k < B; ++k) {
                        const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvecs + k * n + i));
                        s0[k] = _mm256_dpbusd_avx_epi32(s0[k], u, w0);
                        s1[k] = _mm256_dpbusd_avx_epi32(s1[k], u, w1);
                        s2[k] = _mm256_dpbusd_avx_epi32(s2[k], u, w2);
                    }
                }
                const std::int32_t b0 = rowBias[r], b1 = rowBias[r + 1], b2 = rowBias[r + 2];
                for (std::size_t k = 0; k < B; ++k) {
                    out[k * outStride + r] = HorizontalSum256(s0[k]) - b0;
                    out[k * outStride + r + 1] = HorizontalSum256(s1[k]) - b1;
                    out[k * outStride + r + 2] = HorizontalSum256(s2[k]) - b2;
                }
            }
            for (; r + 2 <= rows; r += 2) {
                const std::int8_t* row0 = matrix + r * n;
                const std::int8_t* row1 = row0 + n;
                __m256i s0[B], s1[B];
                for (std::size_t k = 0; k < B; ++k) {
                    s0[k] = s1[k] = _mm256_setzero_si256();
                }
                for (std::size_t i = 0; i < n; i += 32) {
                    const __m256i w0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + i));
                    const __m256i w1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + i));
                    for (std::size_t k = 0; k < B; ++k) {
                        const __m256i u = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvecs + k * n + i));
                        s0[k] = _mm256_dpbusd_avx_epi32(s0[k], u, w0);
                        s1[k] = _mm256_dpbusd_avx_epi32(s1[k], u, w1);
                    }
                }
                const std::int32_t b0 = rowBias[r], b1 = rowBias[r + 1];
                for (std::size_t k = 0; k < B; ++k) {
                    out[k * outStride + r] = HorizontalSum256(s0[k]) - b0;
                    out[k * outStride + r + 1] = HorizontalSum256(s1[k]) - b1;
                }
            }
        }
        for (; r < rows; ++r) {
            const std::int8_t* row = matrix + r * n;
            __m256i s[B];
            for (std::size_t k = 0; k < B; ++k) s[k] = _mm256_setzero_si256();
            for (std::size_t i = 0; i < n; i += 32) {
                const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
                for (std::size_t k = 0; k < B; ++k) {
                    s[k] = _mm256_dpbusd_avx_epi32(s[k], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvecs + k * n + i)), w);
                }
            }
            const std::int32_t bias = rowBias[r];
            for (std::size_t k = 0; k < B; ++k) out[k * outStride + r] = HorizontalSum256(s[k]) - bias;
        }
        return;
    }
    for (; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        __m256i s[B];
        for (std::size_t k = 0; k < B; ++k) s[k] = _mm256_setzero_si256();
        __m256i ws = _mm256_setzero_si256();
        for (std::size_t i = 0; i < n; i += 32) {
            const __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            ws = _mm256_dpbusd_avx_epi32(ws, ones, w);
            for (std::size_t k = 0; k < B; ++k) {
                s[k] = _mm256_dpbusd_avx_epi32(s[k], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(uvecs + k * n + i)), w);
            }
        }
        const std::int32_t bias = HorizontalSum256(ws) * 128;
        for (std::size_t k = 0; k < B; ++k) out[k * outStride + r] = HorizontalSum256(s[k]) - bias;
    }
}

void DotRowsBatchBlockVnni(const std::int8_t* matrix, std::size_t subRows, std::size_t outStride, std::size_t n,
                           const std::int8_t* u, std::size_t batch, std::int32_t* out,
                           const std::int32_t* rowBias) noexcept {
    // Tile by 4 vectors so we always hit the 3x4 register-blocked microkernel
    // (12 accumulators, 0.58 loads/MAC-vec) instead of 1x8 (1.125 loads/MAC-vec).
    std::size_t b = 0;
    for (; b + 4 <= batch; b += 4) {
        DotRowsBatchNVnniPre<4>(matrix, subRows, outStride, n, u + b * n, out + b * outStride, rowBias);
    }
    switch (batch - b) {
        case 3: DotRowsBatchNVnniPre<3>(matrix, subRows, outStride, n, u + b * n, out + b * outStride, rowBias); break;
        case 2: DotRowsBatchNVnniPre<2>(matrix, subRows, outStride, n, u + b * n, out + b * outStride, rowBias); break;
        case 1: DotRowsVnniPre(matrix, subRows, n, u + b * n, out + b * outStride, rowBias); break;
        default: break;
    }
}

void DotRowsBatchBlockAvx2(const std::int8_t* matrix, std::size_t subRows, std::size_t outStride, std::size_t n,
                           const std::int8_t* vectors, std::size_t batch, std::int32_t* out) noexcept {
    // Tile by 4 vectors so we always hit the 2x4 register-blocked microkernel
    // (8 accumulators, 0.75 loads/MAC-vec) instead of 1x8 (1.125 loads/MAC-vec).
    std::size_t b = 0;
    for (; b + 4 <= batch; b += 4) {
        DotRowsBatchNAvx2<4>(matrix, subRows, outStride, n, vectors + b * n, out + b * outStride);
    }
    switch (batch - b) {
        case 3: DotRowsBatchNAvx2<3>(matrix, subRows, outStride, n, vectors + b * n, out + b * outStride); break;
        case 2: DotRowsBatchNAvx2<2>(matrix, subRows, outStride, n, vectors + b * n, out + b * outStride); break;
        case 1: DotRowsAvx2(matrix, subRows, n, vectors + b * n, out + b * outStride); break;
        default: break;
    }
}

std::size_t ChooseDotRowBlock(std::size_t rows, std::size_t n, std::size_t maxWorkers) noexcept {
    // Keep weight tile (rowBlock * n bytes) comfortably inside L1D (~24 KB),
    // rounded to a multiple of 6 (divisible by both 2 and 3 microkernels),
    // and bounded so parallel workers get at least ~2 blocks each for balancing.
    const std::size_t l1Raw = (n > 0) ? (24576 / n) : 60;
    const std::size_t l1Block = std::clamp<std::size_t>((l1Raw / 6) * 6, 12, 60);
    if (maxWorkers <= 1) return l1Block;
    const std::size_t targetBlocks = maxWorkers * 2;
    const std::size_t parRaw = rows / targetBlocks;
    const std::size_t parBlock = std::max<std::size_t>(12, (parRaw / 6) * 6);
    return std::min(l1Block, parBlock);
}

#if defined(_WIN32)
struct DotBatchJob {
    const std::int8_t* matrix;
    std::size_t rows;
    std::size_t n;
    const std::int8_t* vecs;
    std::size_t batch;
    std::int32_t* out;
    const std::int32_t* rowBias;
    bool useVnni;
    std::size_t rowBlock;
    std::size_t numBlocks;
    std::atomic<std::size_t> nextBlock{0};
};

void RunDotBatchBlocks(DotBatchJob& job) noexcept {
    for (;;) {
        const std::size_t blk = job.nextBlock.fetch_add(1, std::memory_order_relaxed);
        if (blk >= job.numBlocks) break;
        const std::size_t r0 = blk * job.rowBlock;
        const std::size_t subRows = std::min(job.rowBlock, job.rows - r0);
        const std::int8_t* subMat = job.matrix + r0 * job.n;
        std::int32_t* subOut = job.out + r0;
        const std::int32_t* subBias = job.rowBias ? job.rowBias + r0 : nullptr;
        if (job.useVnni) {
            DotRowsBatchBlockVnni(subMat, subRows, job.rows, job.n, job.vecs, job.batch, subOut, subBias);
        } else {
            DotRowsBatchBlockAvx2(subMat, subRows, job.rows, job.n, job.vecs, job.batch, subOut);
        }
    }
}

VOID CALLBACK DotBatchWorkCallback(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_WORK) noexcept {
    RunDotBatchBlocks(*static_cast<DotBatchJob*>(ctx));
}

std::size_t ParallelWorkerCap(std::size_t workMacs) noexcept {
    static const unsigned hw = std::thread::hardware_concurrency();
    if (hw <= 2) return 1;
    // Small GEMMs (Tier-0 8L): keep <= 4 workers to avoid dispatch overhead.
    // Heavy GEMMs (Tier-1 70M): cap at 8 workers (matches or beats 12 with
    // lower threadpool synchronization overhead).
    const std::size_t ceiling = (workMacs >= 16'000'000) ? 8 : 4;
    return std::min<std::size_t>(ceiling, std::max<std::size_t>(2, hw / 2));
}
#endif

}  // namespace

void ComputeRowBias(const std::int8_t* matrix, std::size_t rows, std::size_t n, std::vector<std::int32_t>& out) {
    out.resize(rows);
    for (std::size_t r = 0; r < rows; ++r) {
        const std::int8_t* row = matrix + r * n;
        std::int32_t sum = 0;
        for (std::size_t i = 0; i < n; ++i) sum += static_cast<std::int32_t>(row[i]);
        out[r] = sum * 128;
    }
}

void DotRows(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vector,
             std::int32_t* out, const std::int32_t* rowBias) noexcept {
    const Simd simd = CurrentSimd();
    if (simd == Simd::AvxVnni && n % 32 == 0) {
        thread_local std::vector<std::int8_t> uBuf;
        if (uBuf.size() < n) uBuf.resize(n);
        ShiftSignXorAvx2(vector, n, uBuf.data());
        DotRowsVnniPre(matrix, rows, n, uBuf.data(), out, rowBias);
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
                  std::size_t batch, std::int32_t* out, const std::int32_t* rowBias) noexcept {
    if (batch == 0 || rows == 0) return;
    const Simd simd = CurrentSimd();
    if (simd >= Simd::Avx2 && n % 32 == 0) {
        const bool useVnni = (simd == Simd::AvxVnni);
        const std::int8_t* vecs = vectors;
        if (useVnni) {
            thread_local std::vector<std::int8_t> uBuf;
            const std::size_t total = batch * n;
            if (uBuf.size() < total) uBuf.resize(total);
            ShiftSignXorAvx2(vectors, total, uBuf.data());
            vecs = uBuf.data();
        }
        const std::size_t workMacs = rows * n * batch;
#if defined(_WIN32)
        // Dispatch large L1-tiled row blocks across OS threadpool workers
        // (calling thread participates; zero static threads / zero DllMain
        // unload hazard / dynamic block stealing on busy CPUs).
        const std::size_t maxWorkers = ParallelWorkerCap(workMacs);
        const std::size_t rowBlock = ChooseDotRowBlock(rows, n, maxWorkers);
        const std::size_t numBlocks = (rows + rowBlock - 1) / rowBlock;
        if (maxWorkers > 1 && numBlocks >= 4 && batch >= 8 && workMacs >= 3'500'000) {
            const std::size_t workers = std::min(maxWorkers, numBlocks);
            DotBatchJob job{matrix, rows, n, vecs, batch, out, rowBias, useVnni, rowBlock, numBlocks};
            if (PTP_WORK work = CreateThreadpoolWork(DotBatchWorkCallback, &job, nullptr)) {
                for (std::size_t t = 1; t < workers; ++t) SubmitThreadpoolWork(work);
                RunDotBatchBlocks(job);
                WaitForThreadpoolWorkCallbacks(work, FALSE);
                CloseThreadpoolWork(work);
                return;
            }
        }
#else
        const std::size_t rowBlock = ChooseDotRowBlock(rows, n, 1);
#endif
        for (std::size_t r0 = 0; r0 < rows; r0 += rowBlock) {
            const std::size_t subRows = std::min(rowBlock, rows - r0);
            const std::int8_t* subMat = matrix + r0 * n;
            std::int32_t* subOut = out + r0;
            const std::int32_t* subBias = rowBias ? rowBias + r0 : nullptr;
            if (useVnni) {
                DotRowsBatchBlockVnni(subMat, subRows, rows, n, vecs, batch, subOut, subBias);
            } else {
                DotRowsBatchBlockAvx2(subMat, subRows, rows, n, vecs, batch, subOut);
            }
        }
        return;
    }
    for (std::size_t b = 0; b < batch; ++b) {
        DotRows(matrix, rows, n, vectors + b * n, out + b * rows, rowBias);
    }
}

void DequantScale(const std::int32_t* dots, const float* rowScales, float actScale, std::size_t n,
                  float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        DequantScaleAvx2(dots, rowScales, actScale, n, out);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) out[i] = rowScales[i] * actScale * static_cast<float>(dots[i]);
}

void DequantScaleBias(const std::int32_t* dots, const float* rowScales, const float* bias, float actScale,
                      std::size_t n, float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        DequantScaleBiasAvx2(dots, rowScales, bias, actScale, n, out);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) out[i] = rowScales[i] * actScale * static_cast<float>(dots[i]) + bias[i];
}

void DequantAdd(const std::int32_t* dots, const float* rowScales, float actScale, std::size_t n, float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        DequantAddAvx2(dots, rowScales, actScale, n, out);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) out[i] += rowScales[i] * actScale * static_cast<float>(dots[i]);
}

void MulAddFloat(float* out, const float* a, const float* b, std::size_t n) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        MulAddFloatAvx2(out, a, b, n);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) out[i] += a[i] * b[i];
}

void SwiGluDequant(const std::int32_t* dots, const float* wguScale, float actScale, std::size_t ffnDim,
                   float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && ffnDim >= 8) {
        SwiGluDequantAvx2(dots, wguScale, actScale, ffnDim, out);
        return;
    }
    for (std::size_t j = 0; j < ffnDim; ++j) {
        const float g = wguScale[j] * actScale * static_cast<float>(dots[j]);
        const float u = wguScale[ffnDim + j] * actScale * static_cast<float>(dots[ffnDim + j]);
        out[j] = (g * Sigmoid(g)) * u;
    }
}

void GeGluDequant(const std::int32_t* dots, const float* wiScale, float actScale, std::size_t ffnDim,
                  float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && ffnDim >= 8) {
        GeGluDequantAvx2(dots, wiScale, actScale, ffnDim, out);
        return;
    }
    for (std::size_t j = 0; j < ffnDim; ++j) {
        const float a = wiScale[j] * actScale * static_cast<float>(dots[j]);
        const float g = wiScale[ffnDim + j] * actScale * static_cast<float>(dots[ffnDim + j]);
        out[j] = (0.5f * a * (1.0f + std::erff(a * 0.70710678118654752440f))) * g;
    }
}

void RgLruStep(const float* ra, const float* ri, const float* decayRate, const float* prevH, const float* convB,
               const float* by, std::size_t n, float* curH, float* outY) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        RgLruStepAvx2(ra, ri, decayRate, prevH, convB, by, n, curH, outY);
        return;
    }
    for (std::size_t d = 0; d < n; ++d) {
        const float r = Sigmoid(ra[d]);
        const float ig = Sigmoid(ri[d]);
        const float exponent = std::clamp(-8.0f * r * decayRate[d], -20.0f, -1e-4f);
        const float a = std::exp(exponent);
        const float gamma = std::sqrt(std::max(0.0f, 1.0f - a * a) + 1e-4f);
        const float hPrev = prevH ? prevH[d] : 0.0f;
        const float hNew = a * hPrev + gamma * ig * convB[d];
        curH[d] = hNew;
        outY[d] = hNew * (by[d] * Sigmoid(by[d]));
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

void LayerNormNoBias(const float* x, const float* weight, std::size_t n, float eps, float* out) noexcept {
    if (CurrentSimd() >= Simd::Avx2 && n >= 8) {
        LayerNormNoBiasAvx2(x, weight, n, eps, out);
        return;
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) sum += x[i];
    const float mean = static_cast<float>(sum / static_cast<double>(n));
    double varSum = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const float d = x[i] - mean;
        varSum += static_cast<double>(d) * static_cast<double>(d);
    }
    const float inv = 1.0f / std::sqrt(static_cast<float>(varSum / static_cast<double>(n)) + eps);
    for (std::size_t i = 0; i < n; ++i) out[i] = (x[i] - mean) * inv * weight[i];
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
