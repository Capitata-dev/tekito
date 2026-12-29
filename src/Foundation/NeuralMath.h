#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Small helpers the Japanese models share: int8 dot products (AVX-VNNI, AVX2,
// or SSSE3 when the CPU has them), a vector exp sum, and NFKC.
namespace tekito {

enum class Simd { None, Ssse3, Avx2, AvxVnni };
[[nodiscard]] Simd CurrentSimd() noexcept;

// The sum of exp(x[i] - shift), x[i] <= shift.
[[nodiscard]] float SumExp(const float* x, std::size_t n, float shift) noexcept;

// In-place softmax: x[i] = exp(x[i] - maxVal) / sum_j exp(x[j] - maxVal).
void SoftmaxInPlace(float* x, std::size_t n, float maxVal) noexcept;

// Precomputes 128 * sum_i(matrix[r * n + i]) per row so AVX-VNNI dot products
// can skip per-call weight row-sum accumulation.
void ComputeRowBias(const std::int8_t* matrix, std::size_t rows, std::size_t n, std::vector<std::int32_t>& out);

// Each of `rows` rows of `matrix` (n int8 each, n a multiple of 16) dotted
// with `vector`, into `out`; values within +-127.
void DotRows(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vector,
             std::int32_t* out, const std::int32_t* rowBias = nullptr) noexcept;

// Same as DotRows across `batch` input vectors (`vectors[b * n ..]`), writing
// `out[b * rows + r]`. Shares weight loads across vectors in AVX2/AVX-VNNI.
void DotRowsBatch(const std::int8_t* matrix, std::size_t rows, std::size_t n, const std::int8_t* vectors,
                  std::size_t batch, std::int32_t* out, const std::int32_t* rowBias = nullptr) noexcept;

// Fused SwiGLU dequantization: out[j] = SiLU(wguScale[j] * actScale * dots[j])
// * (wguScale[ffnDim + j] * actScale * dots[ffnDim + j]).
void SwiGluDequant(const std::int32_t* dots, const float* wguScale, float actScale, std::size_t ffnDim,
                   float* out) noexcept;

// Fused GeGLU dequantization: out[j] = GELU(wiScale[j] * actScale * dots[j])
// * (wiScale[ffnDim + j] * actScale * dots[ffnDim + j]).
void GeGluDequant(const std::int32_t* dots, const float* wiScale, float actScale, std::size_t ffnDim,
                  float* out) noexcept;

// Vectorized RG-LRU recurrence step + SiLU output gate across `n` SSM channels.
void RgLruStep(const float* ra, const float* ri, const float* decayRate, const float* prevH, const float* convB,
               const float* by, std::size_t n, float* curH, float* outY) noexcept;

// Vectorized int32 -> float dequantization and elementwise FMA helpers.
void DequantScale(const std::int32_t* dots, const float* rowScales, float actScale, std::size_t n, float* out) noexcept;
void DequantScaleBias(const std::int32_t* dots, const float* rowScales, const float* bias, float actScale,
                      std::size_t n, float* out) noexcept;
void DequantAdd(const std::int32_t* dots, const float* rowScales, float actScale, std::size_t n, float* out) noexcept;
void MulAddFloat(float* out, const float* a, const float* b, std::size_t n) noexcept;

// Each of `rows` rows of `matrix` (n floats each, n a multiple of 8) dotted
// with `vector` plus `bias[r]` (when non-null), into `out`.
void DotRowsFloat(const float* matrix, std::size_t rows, std::size_t n, const float* vector, const float* bias,
                  float* out) noexcept;

// out[i] = scales[i] * scale * dots[i], returning max(out).
[[nodiscard]] float ScaleAndMax(const std::int32_t* dots, const float* scales, float scale, std::size_t n,
                                float* out) noexcept;

// Float dot product a . b (n floats).
[[nodiscard]] float DotFloat(const float* a, const float* b, std::size_t n) noexcept;

// out[i] += scale * src[i] (n floats).
void AddScaledFloat(float* out, const float* src, float scale, std::size_t n) noexcept;

// out[i] = x[i] / sqrt(mean(x^2) + eps) * weight[i] (n floats).
void RmsNorm(const float* x, const float* weight, std::size_t n, float eps, float* out) noexcept;

// out[i] = (x[i] - mean(x)) / sqrt(var(x) + eps) * weight[i] (n floats).
void LayerNormNoBias(const float* x, const float* weight, std::size_t n, float eps, float* out) noexcept;

// Dot product of float vector a with int8 vector b (n elements).
[[nodiscard]] float DotFloatInt8(const float* a, const std::int8_t* b, std::size_t n) noexcept;

// `values` as int8 and the scale that gives them back.
float Quantize(const float* values, std::size_t n, std::int8_t* out) noexcept;
float Quantize(const std::vector<float>& values, std::vector<std::int8_t>& out);

[[nodiscard]] inline float Sigmoid(float x) noexcept { return 1.0f / (1.0f + std::exp(-x)); }

// `text` in Unicode normalization form KC (full-width letters half-width).
[[nodiscard]] std::wstring Nfkc(std::wstring_view text);

}  // namespace tekito
