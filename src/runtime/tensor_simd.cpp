#include "tensor_simd.h"
#include "tensor.h"
#include "tensor_kernels.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef SKI_SIMD
#define SKI_SIMD 0
#endif

#if SKI_SIMD && (defined(__x86_64__) || defined(_M_X64)) && \
    (defined(__GNUC__) || defined(__clang__))
#define SKI_TENSOR_AVX2 1
#include <immintrin.h>
#define SKI_AVX2_TARGET __attribute__((target("avx2")))
#define SKI_AVX2_F16C_TARGET __attribute__((target("avx2,f16c,fma")))
#define SKI_AVX2_FMA_TARGET __attribute__((target("avx2,fma")))
#else
#define SKI_TENSOR_AVX2 0
#define SKI_AVX2_TARGET
#endif

/* NEON is baseline on AArch64, so no target attribute or runtime probe is
 * needed.  SKI_TEST_NEON_ON_X86 exists so the NEON kernels can be exercised
 * on x86 through SIMDe's arm_neon.h emulation. */
#if (SKI_SIMD && defined(__aarch64__)) || defined(SKI_TEST_NEON_ON_X86)
#define SKI_TENSOR_NEON 1
#include <arm_neon.h>
#else
#define SKI_TENSOR_NEON 0
#endif

#define SKI_TENSOR_SIMD (SKI_TENSOR_AVX2 || SKI_TENSOR_NEON)

namespace {

#if SKI_TENSOR_AVX2
bool avx2_available() {
    static const bool available = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") != 0;
    }();
    return available;
}

bool f16c_available() {
    static const bool available = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("f16c") != 0 &&
               __builtin_cpu_supports("fma") != 0;
    }();
    return available;
}

bool fma_available() {
    static const bool available = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("fma") != 0;
    }();
    return available;
}
#endif

#if SKI_TENSOR_AVX2
SKI_AVX2_TARGET void add_f32(const float *a, const float *b, float *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        _mm256_storeu_ps(out + i,
                         _mm256_add_ps(_mm256_loadu_ps(a + i),
                                       _mm256_loadu_ps(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] + b[i];
}

SKI_AVX2_TARGET void add_f64(const double *a, const double *b, double *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        _mm256_storeu_pd(out + i,
                         _mm256_add_pd(_mm256_loadu_pd(a + i),
                                       _mm256_loadu_pd(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] + b[i];
}

SKI_AVX2_TARGET void sub_f32(const float *a, const float *b, float *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        _mm256_storeu_ps(out + i,
                         _mm256_sub_ps(_mm256_loadu_ps(a + i),
                                       _mm256_loadu_ps(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] - b[i];
}

SKI_AVX2_TARGET void sub_f64(const double *a, const double *b, double *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        _mm256_storeu_pd(out + i,
                         _mm256_sub_pd(_mm256_loadu_pd(a + i),
                                       _mm256_loadu_pd(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] - b[i];
}

SKI_AVX2_TARGET void mul_f32(const float *a, const float *b, float *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        _mm256_storeu_ps(out + i,
                         _mm256_mul_ps(_mm256_loadu_ps(a + i),
                                       _mm256_loadu_ps(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] * b[i];
}

SKI_AVX2_TARGET void mul_f64(const double *a, const double *b, double *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        _mm256_storeu_pd(out + i,
                         _mm256_mul_pd(_mm256_loadu_pd(a + i),
                                       _mm256_loadu_pd(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] * b[i];
}

SKI_AVX2_TARGET void div_f32(const float *a, const float *b, float *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        _mm256_storeu_ps(out + i,
                         _mm256_div_ps(_mm256_loadu_ps(a + i),
                                       _mm256_loadu_ps(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] / b[i];
}

SKI_AVX2_TARGET void div_f64(const double *a, const double *b, double *out,
                               std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        _mm256_storeu_pd(out + i,
                         _mm256_div_pd(_mm256_loadu_pd(a + i),
                                       _mm256_loadu_pd(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] / b[i];
}

SKI_AVX2_TARGET void scale_f32(const float *a, float factor, float *out,
                                 std::size_t count) {
    const __m256 factor_vector = _mm256_set1_ps(factor);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        _mm256_storeu_ps(out + i,
                         _mm256_mul_ps(_mm256_loadu_ps(a + i), factor_vector));
    for (; i < count; ++i)
        out[i] = a[i] * factor;
}

SKI_AVX2_TARGET void scale_f64(const double *a, double factor, double *out,
                                 std::size_t count) {
    const __m256d factor_vector = _mm256_set1_pd(factor);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        _mm256_storeu_pd(out + i,
                         _mm256_mul_pd(_mm256_loadu_pd(a + i), factor_vector));
    for (; i < count; ++i)
        out[i] = a[i] * factor;
}

SKI_AVX2_TARGET double sum_f32(const float *a, std::size_t count) {
    __m256d low = _mm256_setzero_pd();
    __m256d high = _mm256_setzero_pd();
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        __m256 values = _mm256_loadu_ps(a + i);
        low = _mm256_add_pd(
            low, _mm256_cvtps_pd(_mm256_castps256_ps128(values)));
        high = _mm256_add_pd(
            high, _mm256_cvtps_pd(_mm256_extractf128_ps(values, 1)));
    }
    double lanes[4];
    _mm256_storeu_pd(lanes, _mm256_add_pd(low, high));
    double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < count; ++i)
        sum += (double)a[i];
    return sum;
}

SKI_AVX2_TARGET double sum_f64(const double *a, std::size_t count) {
    __m256d accumulator = _mm256_setzero_pd();
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        accumulator =
            _mm256_add_pd(accumulator, _mm256_loadu_pd(a + i));
    double lanes[4];
    _mm256_storeu_pd(lanes, accumulator);
    double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < count; ++i)
        sum += a[i];
    return sum;
}

SKI_AVX2_TARGET double min_f32(const float *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256 accumulator = _mm256_set1_ps(a[0]);
    std::size_t i = 1;
    for (; i + 8 <= count; i += 8)
        accumulator =
            _mm256_min_ps(accumulator, _mm256_loadu_ps(a + i));
    float lanes[8];
    _mm256_storeu_ps(lanes, accumulator);
    double result = (double)a[0];
    for (float value : lanes)
        result = std::fmin(result, (double)value);
    for (; i < count; ++i)
        result = std::fmin(result, (double)a[i]);
    return result;
}

SKI_AVX2_TARGET double min_f64(const double *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256d accumulator = _mm256_set1_pd(a[0]);
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        accumulator =
            _mm256_min_pd(accumulator, _mm256_loadu_pd(a + i));
    double lanes[4];
    _mm256_storeu_pd(lanes, accumulator);
    double result = a[0];
    for (double value : lanes)
        result = std::fmin(result, value);
    for (; i < count; ++i)
        result = std::fmin(result, a[i]);
    return result;
}

SKI_AVX2_TARGET double max_f32(const float *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256 accumulator = _mm256_set1_ps(a[0]);
    std::size_t i = 1;
    for (; i + 8 <= count; i += 8)
        accumulator =
            _mm256_max_ps(accumulator, _mm256_loadu_ps(a + i));
    float lanes[8];
    _mm256_storeu_ps(lanes, accumulator);
    double result = (double)a[0];
    for (float value : lanes)
        result = std::fmax(result, (double)value);
    for (; i < count; ++i)
        result = std::fmax(result, (double)a[i]);
    return result;
}

SKI_AVX2_TARGET double max_f64(const double *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256d accumulator = _mm256_set1_pd(a[0]);
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        accumulator =
            _mm256_max_pd(accumulator, _mm256_loadu_pd(a + i));
    double lanes[4];
    _mm256_storeu_pd(lanes, accumulator);
    double result = a[0];
    for (double value : lanes)
        result = std::fmax(result, value);
    for (; i < count; ++i)
        result = std::fmax(result, a[i]);
    return result;
}

SKI_AVX2_TARGET void matmul_f32(const float *a, const float *b, float *out,
                                  std::size_t m, std::size_t k,
                                  std::size_t n) {
    std::vector<double> row(n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        std::fill(row.begin(), row.end(), 0.0);
        for (std::size_t p = 0; p < k; ++p) {
            const __m256d factor = _mm256_set1_pd((double)a[i * k + p]);
            std::size_t j = 0;
            for (; j + 4 <= n; j += 4) {
                __m256d values = _mm256_cvtps_pd(
                    _mm_loadu_ps(b + p * n + j));
                __m256d accumulated = _mm256_loadu_pd(row.data() + j);
                accumulated = _mm256_add_pd(
                    accumulated, _mm256_mul_pd(factor, values));
                _mm256_storeu_pd(row.data() + j, accumulated);
            }
            for (; j < n; ++j)
                row[j] += (double)a[i * k + p] * (double)b[p * n + j];
        }
        for (std::size_t j = 0; j < n; ++j)
            out[i * n + j] = (float)row[j];
    }
}

SKI_AVX2_TARGET void matmul_f64(const double *a, const double *b,
                                  double *out, std::size_t m, std::size_t k,
                                  std::size_t n) {
    std::vector<double> row(n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        std::fill(row.begin(), row.end(), 0.0);
        for (std::size_t p = 0; p < k; ++p) {
            const __m256d factor = _mm256_set1_pd(a[i * k + p]);
            std::size_t j = 0;
            for (; j + 4 <= n; j += 4) {
                __m256d accumulated = _mm256_loadu_pd(row.data() + j);
                accumulated = _mm256_add_pd(
                    accumulated,
                    _mm256_mul_pd(factor, _mm256_loadu_pd(b + p * n + j)));
                _mm256_storeu_pd(row.data() + j, accumulated);
            }
            for (; j < n; ++j)
                row[j] += a[i * k + p] * b[p * n + j];
        }
        std::copy(row.begin(), row.end(), out + i * n);
    }
}

SKI_AVX2_TARGET void matmul_i8(const std::int8_t *a, const std::int8_t *b,
                                 std::int32_t *out, std::size_t m,
                                 std::size_t k, std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        std::size_t j = 0;
        for (; j + 32 <= n; j += 32) {
            __m256i acc0 = _mm256_setzero_si256();
            __m256i acc1 = _mm256_setzero_si256();
            __m256i acc2 = _mm256_setzero_si256();
            __m256i acc3 = _mm256_setzero_si256();
            for (std::size_t p = 0; p < k; ++p) {
                const __m256i a16 =
                    _mm256_set1_epi16(static_cast<short>(a[i * k + p]));
                const __m128i bytes0 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j));
                const __m128i bytes1 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j + 16));
                const __m256i product0 =
                    _mm256_mullo_epi16(a16, _mm256_cvtepi8_epi16(bytes0));
                const __m256i product1 =
                    _mm256_mullo_epi16(a16, _mm256_cvtepi8_epi16(bytes1));
                acc0 = _mm256_add_epi32(
                    acc0, _mm256_cvtepi16_epi32(
                              _mm256_castsi256_si128(product0)));
                acc1 = _mm256_add_epi32(
                    acc1, _mm256_cvtepi16_epi32(
                              _mm256_extracti128_si256(product0, 1)));
                acc2 = _mm256_add_epi32(
                    acc2, _mm256_cvtepi16_epi32(
                              _mm256_castsi256_si128(product1)));
                acc3 = _mm256_add_epi32(
                    acc3, _mm256_cvtepi16_epi32(
                              _mm256_extracti128_si256(product1, 1)));
            }
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j), acc0);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 8), acc1);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 16), acc2);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 24), acc3);
        }
        for (; j + 16 <= n; j += 16) {
            __m256i acc0 = _mm256_setzero_si256();
            __m256i acc1 = _mm256_setzero_si256();
            for (std::size_t p = 0; p < k; ++p) {
                const __m128i bytes = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j));
                const __m256i b16 = _mm256_cvtepi8_epi16(bytes);
                const __m256i a16 =
                    _mm256_set1_epi16(static_cast<short>(a[i * k + p]));
                const __m256i product = _mm256_mullo_epi16(a16, b16);
                acc0 = _mm256_add_epi32(
                    acc0, _mm256_cvtepi16_epi32(
                              _mm256_castsi256_si128(product)));
                acc1 = _mm256_add_epi32(
                    acc1, _mm256_cvtepi16_epi32(
                              _mm256_extracti128_si256(product, 1)));
            }
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j), acc0);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 8), acc1);
        }
        for (; j < n; ++j) {
            std::int32_t sum = 0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<std::int32_t>(a[i * k + p]) *
                       static_cast<std::int32_t>(b[p * n + j]);
            out[i * n + j] = sum;
        }
    }
}

SKI_AVX2_F16C_TARGET void matmul_f16(const std::uint16_t *a,
                                       const std::uint16_t *b,
                                       std::uint16_t *out, std::size_t m,
                                       std::size_t k, std::size_t n) {
    std::vector<float> row(k, 0.0f);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t p = 0; p < k; ++p)
            row[p] = tensor_half_to_float(a[i * k + p]);
        std::size_t j = 0;
        for (; j + 16 <= n; j += 16) {
            __m256 acc0 = _mm256_setzero_ps();
            __m256 acc1 = _mm256_setzero_ps();
            for (std::size_t p = 0; p < k; ++p) {
                const __m256 factor = _mm256_set1_ps(row[p]);
                const __m128i bytes0 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j));
                const __m128i bytes1 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j + 8));
                acc0 = _mm256_fmadd_ps(factor, _mm256_cvtph_ps(bytes0), acc0);
                acc1 = _mm256_fmadd_ps(factor, _mm256_cvtph_ps(bytes1), acc1);
            }
            _mm_storeu_si128(
                reinterpret_cast<__m128i *>(out + i * n + j),
                _mm256_cvtps_ph(
                    acc0, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
            _mm_storeu_si128(
                reinterpret_cast<__m128i *>(out + i * n + j + 8),
                _mm256_cvtps_ph(
                    acc1, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
        }
        for (; j + 8 <= n; j += 8) {
            __m256 acc = _mm256_setzero_ps();
            for (std::size_t p = 0; p < k; ++p) {
                const __m128i bytes = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j));
                const __m256 values = _mm256_cvtph_ps(bytes);
                acc = _mm256_fmadd_ps(_mm256_set1_ps(row[p]), values, acc);
            }
            const __m128i packed = _mm256_cvtps_ph(
                acc, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
            _mm_storeu_si128(
                reinterpret_cast<__m128i *>(out + i * n + j), packed);
        }
        for (; j < n; ++j) {
            float sum = 0.0f;
            for (std::size_t p = 0; p < k; ++p)
                sum += row[p] * tensor_half_to_float(b[p * n + j]);
            out[i * n + j] = tensor_float_to_half(sum);
        }
    }
}

SKI_AVX2_FMA_TARGET __m256 load_bf16(const std::uint16_t *p) {
    const __m128i packed = _mm_loadu_si128(
        reinterpret_cast<const __m128i *>(p));
    __m256i wide = _mm256_cvtepu16_epi32(packed);
    wide = _mm256_slli_epi32(wide, 16);
    return _mm256_castsi256_ps(wide);
}

SKI_AVX2_FMA_TARGET void store_bf16(std::uint16_t *p, __m256 value) {
    __m256i bits = _mm256_castps_si256(value);
    const __m256i lsb = _mm256_and_si256(
        _mm256_srli_epi32(bits, 16), _mm256_set1_epi32(1));
    bits = _mm256_add_epi32(
        bits, _mm256_add_epi32(_mm256_set1_epi32(0x7FFF), lsb));
    bits = _mm256_srli_epi32(bits, 16);
    const __m128i low = _mm256_castsi256_si128(bits);
    const __m128i high = _mm256_extracti128_si256(bits, 1);
    _mm_storeu_si128(
        reinterpret_cast<__m128i *>(p), _mm_packus_epi32(low, high));
}

SKI_AVX2_FMA_TARGET void matmul_bf16(const std::uint16_t *a,
                                       const std::uint16_t *b,
                                       std::uint16_t *out, std::size_t m,
                                       std::size_t k, std::size_t n) {
    std::vector<float> row(k, 0.0f);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t p = 0; p < k; ++p)
            row[p] = tensor_bf16_to_float(a[i * k + p]);
        std::size_t j = 0;
        for (; j + 16 <= n; j += 16) {
            __m256 acc0 = _mm256_setzero_ps();
            __m256 acc1 = _mm256_setzero_ps();
            for (std::size_t p = 0; p < k; ++p) {
                const __m256 factor = _mm256_set1_ps(row[p]);
                acc0 = _mm256_fmadd_ps(
                    factor, load_bf16(b + p * n + j), acc0);
                acc1 = _mm256_fmadd_ps(
                    factor, load_bf16(b + p * n + j + 8), acc1);
            }
            store_bf16(out + i * n + j, acc0);
            store_bf16(out + i * n + j + 8, acc1);
        }
        for (; j + 8 <= n; j += 8) {
            __m256 acc = _mm256_setzero_ps();
            for (std::size_t p = 0; p < k; ++p)
                acc = _mm256_fmadd_ps(
                    _mm256_set1_ps(row[p]), load_bf16(b + p * n + j), acc);
            store_bf16(out + i * n + j, acc);
        }
        for (; j < n; ++j) {
            float sum = 0.0f;
            for (std::size_t p = 0; p < k; ++p)
                sum += row[p] * tensor_bf16_to_float(b[p * n + j]);
            out[i * n + j] = tensor_float_to_bf16(sum);
        }
    }
}

SKI_AVX2_TARGET inline __m256 apply_binary(__m256 left, __m256 right,
                                             int op) {
    switch (op) {
        case TENSOR_ADD: return _mm256_add_ps(left, right);
        case TENSOR_SUB: return _mm256_sub_ps(left, right);
        case TENSOR_MUL: return _mm256_mul_ps(left, right);
        case TENSOR_DIV: return _mm256_div_ps(left, right);
    }
    return left;
}

SKI_AVX2_F16C_TARGET void binary_f16(const std::uint16_t *a,
                                       const std::uint16_t *b,
                                       std::uint16_t *out,
                                       std::size_t count, int op) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 left = _mm256_cvtph_ps(_mm_loadu_si128(
            reinterpret_cast<const __m128i *>(a + i)));
        const __m256 right = _mm256_cvtph_ps(_mm_loadu_si128(
            reinterpret_cast<const __m128i *>(b + i)));
        const __m256 result = apply_binary(left, right, op);
        _mm_storeu_si128(
            reinterpret_cast<__m128i *>(out + i),
            _mm256_cvtps_ph(result,
                            _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
    }
    for (; i < count; ++i) {
        const float left = tensor_half_to_float(a[i]);
        const float right = tensor_half_to_float(b[i]);
        float result = left;
        switch (op) {
            case TENSOR_ADD: result = left + right; break;
            case TENSOR_SUB: result = left - right; break;
            case TENSOR_MUL: result = left * right; break;
            case TENSOR_DIV: result = left / right; break;
        }
        out[i] = tensor_float_to_half(result);
    }
}

SKI_AVX2_FMA_TARGET void binary_bf16(const std::uint16_t *a,
                                       const std::uint16_t *b,
                                       std::uint16_t *out,
                                       std::size_t count, int op) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 left = load_bf16(a + i);
        const __m256 right = load_bf16(b + i);
        store_bf16(out + i, apply_binary(left, right, op));
    }
    for (; i < count; ++i) {
        const float left = tensor_bf16_to_float(a[i]);
        const float right = tensor_bf16_to_float(b[i]);
        float result = left;
        switch (op) {
            case TENSOR_ADD: result = left + right; break;
            case TENSOR_SUB: result = left - right; break;
            case TENSOR_MUL: result = left * right; break;
            case TENSOR_DIV: result = left / right; break;
        }
        out[i] = tensor_float_to_bf16(result);
    }
}

SKI_AVX2_F16C_TARGET void scale_f16(const std::uint16_t *a, float factor,
                                      std::uint16_t *out,
                                      std::size_t count) {
    const __m256 scale = _mm256_set1_ps(factor);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 values = _mm256_cvtph_ps(_mm_loadu_si128(
            reinterpret_cast<const __m128i *>(a + i)));
        _mm_storeu_si128(
            reinterpret_cast<__m128i *>(out + i),
            _mm256_cvtps_ph(_mm256_mul_ps(values, scale),
                            _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
    }
    for (; i < count; ++i)
        out[i] = tensor_float_to_half(tensor_half_to_float(a[i]) * factor);
}

SKI_AVX2_FMA_TARGET void scale_bf16(const std::uint16_t *a, float factor,
                                      std::uint16_t *out,
                                      std::size_t count) {
    const __m256 scale = _mm256_set1_ps(factor);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        store_bf16(out + i, _mm256_mul_ps(load_bf16(a + i), scale));
    for (; i < count; ++i)
        out[i] = tensor_float_to_bf16(tensor_bf16_to_float(a[i]) * factor);
}

SKI_AVX2_TARGET double horizontal_sum_f32(__m256 values) {
    const __m256d low = _mm256_cvtps_pd(_mm256_castps256_ps128(values));
    const __m256d high = _mm256_cvtps_pd(_mm256_extractf128_ps(values, 1));
    double lanes[4];
    _mm256_storeu_pd(lanes, _mm256_add_pd(low, high));
    return lanes[0] + lanes[1] + lanes[2] + lanes[3];
}

SKI_AVX2_F16C_TARGET double sum_f16(const std::uint16_t *a,
                                      std::size_t count) {
    double sum = 0.0;
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        sum += horizontal_sum_f32(_mm256_cvtph_ps(_mm_loadu_si128(
            reinterpret_cast<const __m128i *>(a + i))));
    for (; i < count; ++i)
        sum += static_cast<double>(tensor_half_to_float(a[i]));
    return sum;
}

SKI_AVX2_FMA_TARGET double sum_bf16(const std::uint16_t *a,
                                      std::size_t count) {
    double sum = 0.0;
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        sum += horizontal_sum_f32(load_bf16(a + i));
    for (; i < count; ++i)
        sum += static_cast<double>(tensor_bf16_to_float(a[i]));
    return sum;
}

SKI_AVX2_F16C_TARGET double min_f16(const std::uint16_t *a,
                                      std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256 acc = _mm256_set1_ps(tensor_half_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 8 <= count; i += 8)
        acc = _mm256_min_ps(acc, _mm256_cvtph_ps(_mm_loadu_si128(
                                     reinterpret_cast<const __m128i *>(a + i))));
    float lanes[8];
    _mm256_storeu_ps(lanes, acc);
    double result = static_cast<double>(tensor_half_to_float(a[0]));
    for (float value : lanes)
        result = std::fmin(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmin(
            result, static_cast<double>(tensor_half_to_float(a[i])));
    return result;
}

SKI_AVX2_F16C_TARGET double max_f16(const std::uint16_t *a,
                                      std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256 acc = _mm256_set1_ps(tensor_half_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 8 <= count; i += 8)
        acc = _mm256_max_ps(acc, _mm256_cvtph_ps(_mm_loadu_si128(
                                     reinterpret_cast<const __m128i *>(a + i))));
    float lanes[8];
    _mm256_storeu_ps(lanes, acc);
    double result = static_cast<double>(tensor_half_to_float(a[0]));
    for (float value : lanes)
        result = std::fmax(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmax(
            result, static_cast<double>(tensor_half_to_float(a[i])));
    return result;
}

SKI_AVX2_FMA_TARGET double min_bf16(const std::uint16_t *a,
                                      std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256 acc = _mm256_set1_ps(tensor_bf16_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 8 <= count; i += 8)
        acc = _mm256_min_ps(acc, load_bf16(a + i));
    float lanes[8];
    _mm256_storeu_ps(lanes, acc);
    double result = static_cast<double>(tensor_bf16_to_float(a[0]));
    for (float value : lanes)
        result = std::fmin(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmin(
            result, static_cast<double>(tensor_bf16_to_float(a[i])));
    return result;
}

SKI_AVX2_FMA_TARGET double max_bf16(const std::uint16_t *a,
                                      std::size_t count) {
    if (count == 0)
        return 0.0;
    __m256 acc = _mm256_set1_ps(tensor_bf16_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 8 <= count; i += 8)
        acc = _mm256_max_ps(acc, load_bf16(a + i));
    float lanes[8];
    _mm256_storeu_ps(lanes, acc);
    double result = static_cast<double>(tensor_bf16_to_float(a[0]));
    for (float value : lanes)
        result = std::fmax(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmax(
            result, static_cast<double>(tensor_bf16_to_float(a[i])));
    return result;
}

SKI_AVX2_TARGET std::uint64_t sum_u8(const std::uint8_t *a,
                                    std::size_t count) {
    __m256i accumulator = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 32 <= count; i += 32) {
        const __m256i values =
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i));
        accumulator = _mm256_add_epi64(
            accumulator,
            _mm256_sad_epu8(values, _mm256_setzero_si256()));
    }
    alignas(32) std::uint64_t lanes[4];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t total = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < count; ++i)
        total += a[i];
    return total;
}

SKI_AVX2_TARGET std::uint64_t sum_u16(const std::uint16_t *a,
                                     std::size_t count) {
    const __m256i ones = _mm256_set1_epi16(1);
    const __m256i bias = _mm256_set1_epi16(static_cast<short>(0x8000));
    __m256i low = _mm256_setzero_si256();
    __m256i high = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 16 <= count; i += 16) {
        const __m256i values =
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i));
        const __m256i signed_values = _mm256_xor_si256(values, bias);
        const __m256i pairs = _mm256_madd_epi16(signed_values, ones);
        low = _mm256_add_epi64(
            low, _mm256_cvtepi32_epi64(_mm256_castsi256_si128(pairs)));
        high = _mm256_add_epi64(
            high, _mm256_cvtepi32_epi64(_mm256_extracti128_si256(pairs, 1)));
    }
    alignas(32) std::int64_t lanes[8];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), low);
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes + 4), high);
    __int128 total = 0;
    for (std::int64_t lane : lanes)
        total += lane;
    total += static_cast<__int128>(32768) * static_cast<__int128>(i);
    for (; i < count; ++i)
        total += a[i];
    return static_cast<std::uint64_t>(total);
}

SKI_AVX2_TARGET std::uint64_t sum_u32(const std::uint32_t *a,
                                     std::size_t count) {
    __m256i low = _mm256_setzero_si256();
    __m256i high = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256i values =
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i));
        low = _mm256_add_epi64(
            low, _mm256_cvtepu32_epi64(_mm256_castsi256_si128(values)));
        high = _mm256_add_epi64(
            high, _mm256_cvtepu32_epi64(_mm256_extracti128_si256(values, 1)));
    }
    alignas(32) std::uint64_t lanes[8];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), low);
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes + 4), high);
    unsigned __int128 total = 0;
    for (std::uint64_t lane : lanes)
        total += lane;
    for (; i < count; ++i)
        total += a[i];
    return static_cast<std::uint64_t>(total);
}

SKI_AVX2_TARGET std::uint64_t min_u8(const std::uint8_t *a,
                                    std::size_t count) {
    if (count == 0)
        return 0;
    __m256i accumulator = _mm256_set1_epi8(static_cast<char>(0xFF));
    std::size_t i = 0;
    for (; i + 32 <= count; i += 32)
        accumulator = _mm256_min_epu8(
            accumulator,
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i)));
    alignas(32) std::uint8_t lanes[32];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t result = 0xFF;
    for (std::uint8_t lane : lanes)
        result = std::min<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::min<std::uint64_t>(result, a[i]);
    return result;
}

SKI_AVX2_TARGET std::uint64_t max_u8(const std::uint8_t *a,
                                    std::size_t count) {
    if (count == 0)
        return 0;
    __m256i accumulator = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 32 <= count; i += 32)
        accumulator = _mm256_max_epu8(
            accumulator,
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i)));
    alignas(32) std::uint8_t lanes[32];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t result = 0;
    for (std::uint8_t lane : lanes)
        result = std::max<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::max<std::uint64_t>(result, a[i]);
    return result;
}

SKI_AVX2_TARGET std::uint64_t min_u16(const std::uint16_t *a,
                                     std::size_t count) {
    if (count == 0)
        return 0;
    __m256i accumulator = _mm256_set1_epi16(static_cast<short>(0xFFFF));
    std::size_t i = 0;
    for (; i + 16 <= count; i += 16)
        accumulator = _mm256_min_epu16(
            accumulator,
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i)));
    alignas(32) std::uint16_t lanes[16];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t result = 0xFFFF;
    for (std::uint16_t lane : lanes)
        result = std::min<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::min<std::uint64_t>(result, a[i]);
    return result;
}

SKI_AVX2_TARGET std::uint64_t max_u16(const std::uint16_t *a,
                                     std::size_t count) {
    if (count == 0)
        return 0;
    __m256i accumulator = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 16 <= count; i += 16)
        accumulator = _mm256_max_epu16(
            accumulator,
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i)));
    alignas(32) std::uint16_t lanes[16];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t result = 0;
    for (std::uint16_t lane : lanes)
        result = std::max<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::max<std::uint64_t>(result, a[i]);
    return result;
}

SKI_AVX2_TARGET std::uint64_t min_u32(const std::uint32_t *a,
                                     std::size_t count) {
    if (count == 0)
        return 0;
    __m256i accumulator = _mm256_set1_epi32(-1);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        accumulator = _mm256_min_epu32(
            accumulator,
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i)));
    alignas(32) std::uint32_t lanes[8];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t result = 0xFFFFFFFFu;
    for (std::uint32_t lane : lanes)
        result = std::min<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::min<std::uint64_t>(result, a[i]);
    return result;
}

SKI_AVX2_TARGET std::uint64_t max_u32(const std::uint32_t *a,
                                     std::size_t count) {
    if (count == 0)
        return 0;
    __m256i accumulator = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        accumulator = _mm256_max_epu32(
            accumulator,
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + i)));
    alignas(32) std::uint32_t lanes[8];
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), accumulator);
    std::uint64_t result = 0;
    for (std::uint32_t lane : lanes)
        result = std::max<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::max<std::uint64_t>(result, a[i]);
    return result;
}

SKI_AVX2_TARGET void matmul_u8(const std::uint8_t *a, const std::uint8_t *b,
                              std::int32_t *out, std::size_t m,
                              std::size_t k, std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        std::size_t j = 0;
        for (; j + 32 <= n; j += 32) {
            __m256i acc0 = _mm256_setzero_si256();
            __m256i acc1 = _mm256_setzero_si256();
            __m256i acc2 = _mm256_setzero_si256();
            __m256i acc3 = _mm256_setzero_si256();
            for (std::size_t p = 0; p < k; ++p) {
                const __m256i a16 = _mm256_set1_epi16(
                    static_cast<short>(a[i * k + p]));
                const __m128i bytes0 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j));
                const __m128i bytes1 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j + 16));
                const __m256i product0 =
                    _mm256_mullo_epi16(a16, _mm256_cvtepu8_epi16(bytes0));
                const __m256i product1 =
                    _mm256_mullo_epi16(a16, _mm256_cvtepu8_epi16(bytes1));
                acc0 = _mm256_add_epi32(
                    acc0, _mm256_cvtepu16_epi32(
                              _mm256_castsi256_si128(product0)));
                acc1 = _mm256_add_epi32(
                    acc1, _mm256_cvtepu16_epi32(
                              _mm256_extracti128_si256(product0, 1)));
                acc2 = _mm256_add_epi32(
                    acc2, _mm256_cvtepu16_epi32(
                              _mm256_castsi256_si128(product1)));
                acc3 = _mm256_add_epi32(
                    acc3, _mm256_cvtepu16_epi32(
                              _mm256_extracti128_si256(product1, 1)));
            }
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j), acc0);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 8), acc1);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 16), acc2);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 24), acc3);
        }
        for (; j + 16 <= n; j += 16) {
            __m256i acc0 = _mm256_setzero_si256();
            __m256i acc1 = _mm256_setzero_si256();
            for (std::size_t p = 0; p < k; ++p) {
                const __m128i bytes = _mm_loadu_si128(
                    reinterpret_cast<const __m128i *>(b + p * n + j));
                const __m256i b16 = _mm256_cvtepu8_epi16(bytes);
                const __m256i a16 = _mm256_set1_epi16(
                    static_cast<short>(a[i * k + p]));
                const __m256i product = _mm256_mullo_epi16(a16, b16);
                acc0 = _mm256_add_epi32(
                    acc0, _mm256_cvtepu16_epi32(
                              _mm256_castsi256_si128(product)));
                acc1 = _mm256_add_epi32(
                    acc1, _mm256_cvtepu16_epi32(
                              _mm256_extracti128_si256(product, 1)));
            }
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j), acc0);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i *>(out + i * n + j + 8), acc1);
        }
        for (; j < n; ++j) {
            std::int32_t sum = 0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<std::int32_t>(a[i * k + p]) *
                       static_cast<std::int32_t>(b[p * n + j]);
            out[i * n + j] = sum;
        }
    }
}

#endif // SKI_TENSOR_AVX2

#if SKI_TENSOR_NEON

void add_f32(const float *a, const float *b, float *out, std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        vst1q_f32(out + i, vaddq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] + b[i];
}

void add_f64(const double *a, const double *b, double *out,
             std::size_t count) {
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2)
        vst1q_f64(out + i, vaddq_f64(vld1q_f64(a + i), vld1q_f64(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] + b[i];
}

void sub_f32(const float *a, const float *b, float *out, std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        vst1q_f32(out + i, vsubq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] - b[i];
}

void sub_f64(const double *a, const double *b, double *out,
             std::size_t count) {
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2)
        vst1q_f64(out + i, vsubq_f64(vld1q_f64(a + i), vld1q_f64(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] - b[i];
}

void mul_f32(const float *a, const float *b, float *out, std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        vst1q_f32(out + i, vmulq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] * b[i];
}

void mul_f64(const double *a, const double *b, double *out,
             std::size_t count) {
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2)
        vst1q_f64(out + i, vmulq_f64(vld1q_f64(a + i), vld1q_f64(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] * b[i];
}

void div_f32(const float *a, const float *b, float *out, std::size_t count) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        vst1q_f32(out + i, vdivq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] / b[i];
}

void div_f64(const double *a, const double *b, double *out,
             std::size_t count) {
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2)
        vst1q_f64(out + i, vdivq_f64(vld1q_f64(a + i), vld1q_f64(b + i)));
    for (; i < count; ++i)
        out[i] = a[i] / b[i];
}

void scale_f32(const float *a, float factor, float *out, std::size_t count) {
    const float32x4_t factor_vector = vdupq_n_f32(factor);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        vst1q_f32(out + i, vmulq_f32(vld1q_f32(a + i), factor_vector));
    for (; i < count; ++i)
        out[i] = a[i] * factor;
}

void scale_f64(const double *a, double factor, double *out,
               std::size_t count) {
    const float64x2_t factor_vector = vdupq_n_f64(factor);
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2)
        vst1q_f64(out + i, vmulq_f64(vld1q_f64(a + i), factor_vector));
    for (; i < count; ++i)
        out[i] = a[i] * factor;
}

double sum_f32(const float *a, std::size_t count) {
    float64x2_t low = vdupq_n_f64(0.0);
    float64x2_t high = vdupq_n_f64(0.0);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        const float32x4_t values = vld1q_f32(a + i);
        low = vaddq_f64(low, vcvt_f64_f32(vget_low_f32(values)));
        high = vaddq_f64(high, vcvt_f64_f32(vget_high_f32(values)));
    }
    double sum = vgetq_lane_f64(low, 0) + vgetq_lane_f64(low, 1) +
                 vgetq_lane_f64(high, 0) + vgetq_lane_f64(high, 1);
    for (; i < count; ++i)
        sum += (double)a[i];
    return sum;
}

double sum_f64(const double *a, std::size_t count) {
    float64x2_t accumulator = vdupq_n_f64(0.0);
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2)
        accumulator = vaddq_f64(accumulator, vld1q_f64(a + i));
    double sum = vgetq_lane_f64(accumulator, 0) +
                 vgetq_lane_f64(accumulator, 1);
    for (; i < count; ++i)
        sum += a[i];
    return sum;
}

double min_f32(const float *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float32x4_t accumulator = vdupq_n_f32(a[0]);
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        accumulator = vminq_f32(accumulator, vld1q_f32(a + i));
    float lanes[4];
    vst1q_f32(lanes, accumulator);
    double result = (double)a[0];
    for (float value : lanes)
        result = std::fmin(result, (double)value);
    for (; i < count; ++i)
        result = std::fmin(result, (double)a[i]);
    return result;
}

double min_f64(const double *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float64x2_t accumulator = vdupq_n_f64(a[0]);
    std::size_t i = 1;
    for (; i + 2 <= count; i += 2)
        accumulator = vminq_f64(accumulator, vld1q_f64(a + i));
    double lanes[2];
    vst1q_f64(lanes, accumulator);
    double result = a[0];
    for (double value : lanes)
        result = std::fmin(result, value);
    for (; i < count; ++i)
        result = std::fmin(result, a[i]);
    return result;
}

double max_f32(const float *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float32x4_t accumulator = vdupq_n_f32(a[0]);
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        accumulator = vmaxq_f32(accumulator, vld1q_f32(a + i));
    float lanes[4];
    vst1q_f32(lanes, accumulator);
    double result = (double)a[0];
    for (float value : lanes)
        result = std::fmax(result, (double)value);
    for (; i < count; ++i)
        result = std::fmax(result, (double)a[i]);
    return result;
}

double max_f64(const double *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float64x2_t accumulator = vdupq_n_f64(a[0]);
    std::size_t i = 1;
    for (; i + 2 <= count; i += 2)
        accumulator = vmaxq_f64(accumulator, vld1q_f64(a + i));
    double lanes[2];
    vst1q_f64(lanes, accumulator);
    double result = a[0];
    for (double value : lanes)
        result = std::fmax(result, value);
    for (; i < count; ++i)
        result = std::fmax(result, a[i]);
    return result;
}

void matmul_f32(const float *a, const float *b, float *out, std::size_t m,
                std::size_t k, std::size_t n) {
    std::vector<double> row(n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        std::fill(row.begin(), row.end(), 0.0);
        for (std::size_t p = 0; p < k; ++p) {
            const float64x2_t factor = vdupq_n_f64((double)a[i * k + p]);
            std::size_t j = 0;
            for (; j + 2 <= n; j += 2) {
                const float64x2_t values =
                    vcvt_f64_f32(vld1_f32(b + p * n + j));
                const float64x2_t accumulated = vld1q_f64(row.data() + j);
                vst1q_f64(row.data() + j,
                          vfmaq_f64(accumulated, factor, values));
            }
            for (; j < n; ++j)
                row[j] += (double)a[i * k + p] * (double)b[p * n + j];
        }
        for (std::size_t j = 0; j < n; ++j)
            out[i * n + j] = (float)row[j];
    }
}

void matmul_f64(const double *a, const double *b, double *out,
                std::size_t m, std::size_t k, std::size_t n) {
    std::vector<double> row(n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        std::fill(row.begin(), row.end(), 0.0);
        for (std::size_t p = 0; p < k; ++p) {
            const float64x2_t factor = vdupq_n_f64(a[i * k + p]);
            std::size_t j = 0;
            for (; j + 2 <= n; j += 2) {
                const float64x2_t accumulated = vld1q_f64(row.data() + j);
                vst1q_f64(row.data() + j,
                          vfmaq_f64(accumulated, factor,
                                    vld1q_f64(b + p * n + j)));
            }
            for (; j < n; ++j)
                row[j] += a[i * k + p] * b[p * n + j];
        }
        std::copy(row.begin(), row.end(), out + i * n);
    }
}

void matmul_i8(const std::int8_t *a, const std::int8_t *b, std::int32_t *out,
               std::size_t m, std::size_t k, std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        std::size_t j = 0;
        for (; j + 16 <= n; j += 16) {
            int32x4_t acc0 = vdupq_n_s32(0);
            int32x4_t acc1 = vdupq_n_s32(0);
            int32x4_t acc2 = vdupq_n_s32(0);
            int32x4_t acc3 = vdupq_n_s32(0);
            for (std::size_t p = 0; p < k; ++p) {
                const int16x8_t a16 = vdupq_n_s16(a[i * k + p]);
                const int8x16_t bytes = vld1q_s8(b + p * n + j);
                const int16x8_t product0 = vmulq_s16(a16, vmovl_s8(
                    vget_low_s8(bytes)));
                const int16x8_t product1 = vmulq_s16(a16, vmovl_high_s8(
                    bytes));
                acc0 = vaddq_s32(acc0, vmovl_s16(vget_low_s16(product0)));
                acc1 = vaddq_s32(acc1, vmovl_high_s16(product0));
                acc2 = vaddq_s32(acc2, vmovl_s16(vget_low_s16(product1)));
                acc3 = vaddq_s32(acc3, vmovl_high_s16(product1));
            }
            vst1q_s32(out + i * n + j, acc0);
            vst1q_s32(out + i * n + j + 4, acc1);
            vst1q_s32(out + i * n + j + 8, acc2);
            vst1q_s32(out + i * n + j + 12, acc3);
        }
        for (; j + 8 <= n; j += 8) {
            int32x4_t acc0 = vdupq_n_s32(0);
            int32x4_t acc1 = vdupq_n_s32(0);
            for (std::size_t p = 0; p < k; ++p) {
                const int16x8_t a16 = vdupq_n_s16(a[i * k + p]);
                const int8x8_t bytes = vld1_s8(b + p * n + j);
                const int16x8_t product = vmulq_s16(a16, vmovl_s8(bytes));
                acc0 = vaddq_s32(acc0, vmovl_s16(vget_low_s16(product)));
                acc1 = vaddq_s32(acc1, vmovl_high_s16(product));
            }
            vst1q_s32(out + i * n + j, acc0);
            vst1q_s32(out + i * n + j + 4, acc1);
        }
        for (; j < n; ++j) {
            std::int32_t sum = 0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<std::int32_t>(a[i * k + p]) *
                       static_cast<std::int32_t>(b[p * n + j]);
            out[i * n + j] = sum;
        }
    }
}

void matmul_f16(const std::uint16_t *a, const std::uint16_t *b,
                std::uint16_t *out, std::size_t m, std::size_t k,
                std::size_t n) {
    std::vector<float> row(k, 0.0f);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t p = 0; p < k; ++p)
            row[p] = tensor_half_to_float(a[i * k + p]);
        std::size_t j = 0;
        for (; j + 8 <= n; j += 8) {
            float32x4_t acc0 = vdupq_n_f32(0.0f);
            float32x4_t acc1 = vdupq_n_f32(0.0f);
            for (std::size_t p = 0; p < k; ++p) {
                const float32x4_t factor = vdupq_n_f32(row[p]);
                const uint16x8_t bytes = vld1q_u16(b + p * n + j);
                acc0 = vfmaq_f32(
                    acc0, factor,
                    vcvt_f32_f16(vreinterpret_f16_u16(
                        vget_low_u16(bytes))));
                acc1 = vfmaq_f32(
                    acc1, factor,
                    vcvt_f32_f16(vreinterpret_f16_u16(
                        vget_high_u16(bytes))));
            }
            vst1q_u16(out + i * n + j,
                      vreinterpretq_u16_f16(
                          vcombine_f16(vcvt_f16_f32(acc0),
                                       vcvt_f16_f32(acc1))));
        }
        for (; j + 4 <= n; j += 4) {
            float32x4_t acc = vdupq_n_f32(0.0f);
            for (std::size_t p = 0; p < k; ++p) {
                const uint16x4_t bytes = vld1_u16(b + p * n + j);
                acc = vfmaq_f32(
                    acc, vdupq_n_f32(row[p]),
                    vcvt_f32_f16(vreinterpret_f16_u16(bytes)));
            }
            vst1_u16(out + i * n + j,
                     vreinterpret_u16_f16(vcvt_f16_f32(acc)));
        }
        for (; j < n; ++j) {
            float sum = 0.0f;
            for (std::size_t p = 0; p < k; ++p)
                sum += row[p] * tensor_half_to_float(b[p * n + j]);
            out[i * n + j] = tensor_float_to_half(sum);
        }
    }
}

float32x4_t load_bf16(const std::uint16_t *p) {
    const uint16x4_t packed = vld1_u16(p);
    const uint32x4_t wide = vmovl_u16(packed);
    return vreinterpretq_f32_u32(vshlq_n_u32(wide, 16));
}

void store_bf16(std::uint16_t *p, float32x4_t value) {
    uint32x4_t bits = vreinterpretq_u32_f32(value);
    const uint32x4_t lsb =
        vandq_u32(vshrq_n_u32(bits, 16), vdupq_n_u32(1));
    bits = vaddq_u32(bits, vaddq_u32(vdupq_n_u32(0x7FFF), lsb));
    bits = vshrq_n_u32(bits, 16);
    vst1_u16(p, vqmovn_u32(bits));
}

void matmul_bf16(const std::uint16_t *a, const std::uint16_t *b,
                 std::uint16_t *out, std::size_t m, std::size_t k,
                 std::size_t n) {
    std::vector<float> row(k, 0.0f);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t p = 0; p < k; ++p)
            row[p] = tensor_bf16_to_float(a[i * k + p]);
        std::size_t j = 0;
        for (; j + 8 <= n; j += 8) {
            float32x4_t acc0 = vdupq_n_f32(0.0f);
            float32x4_t acc1 = vdupq_n_f32(0.0f);
            for (std::size_t p = 0; p < k; ++p) {
                const float32x4_t factor = vdupq_n_f32(row[p]);
                acc0 = vfmaq_f32(acc0, factor, load_bf16(b + p * n + j));
                acc1 = vfmaq_f32(acc1, factor,
                                load_bf16(b + p * n + j + 4));
            }
            store_bf16(out + i * n + j, acc0);
            store_bf16(out + i * n + j + 4, acc1);
        }
        for (; j + 4 <= n; j += 4) {
            float32x4_t acc = vdupq_n_f32(0.0f);
            for (std::size_t p = 0; p < k; ++p)
                acc = vfmaq_f32(acc, vdupq_n_f32(row[p]),
                               load_bf16(b + p * n + j));
            store_bf16(out + i * n + j, acc);
        }
        for (; j < n; ++j) {
            float sum = 0.0f;
            for (std::size_t p = 0; p < k; ++p)
                sum += row[p] * tensor_bf16_to_float(b[p * n + j]);
            out[i * n + j] = tensor_float_to_bf16(sum);
        }
    }
}

float32x4_t apply_binary(float32x4_t left, float32x4_t right, int op) {
    switch (op) {
        case TENSOR_ADD: return vaddq_f32(left, right);
        case TENSOR_SUB: return vsubq_f32(left, right);
        case TENSOR_MUL: return vmulq_f32(left, right);
        case TENSOR_DIV: return vdivq_f32(left, right);
    }
    return left;
}

void binary_f16(const std::uint16_t *a, const std::uint16_t *b,
                std::uint16_t *out, std::size_t count, int op) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const uint16x8_t left_packed = vld1q_u16(a + i);
        const uint16x8_t right_packed = vld1q_u16(b + i);
        const float32x4_t left0 =
            vcvt_f32_f16(vreinterpret_f16_u16(vget_low_u16(left_packed)));
        const float32x4_t left1 =
            vcvt_f32_f16(vreinterpret_f16_u16(vget_high_u16(left_packed)));
        const float32x4_t right0 =
            vcvt_f32_f16(vreinterpret_f16_u16(vget_low_u16(right_packed)));
        const float32x4_t right1 =
            vcvt_f32_f16(vreinterpret_f16_u16(vget_high_u16(right_packed)));
        vst1q_u16(out + i,
                  vreinterpretq_u16_f16(
                      vcombine_f16(vcvt_f16_f32(apply_binary(left0, right0, op)),
                                   vcvt_f16_f32(
                                       apply_binary(left1, right1, op)))));
    }
    for (; i < count; ++i) {
        const float left = tensor_half_to_float(a[i]);
        const float right = tensor_half_to_float(b[i]);
        float result = left;
        switch (op) {
            case TENSOR_ADD: result = left + right; break;
            case TENSOR_SUB: result = left - right; break;
            case TENSOR_MUL: result = left * right; break;
            case TENSOR_DIV: result = left / right; break;
        }
        out[i] = tensor_float_to_half(result);
    }
}

void binary_bf16(const std::uint16_t *a, const std::uint16_t *b,
                 std::uint16_t *out, std::size_t count, int op) {
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        store_bf16(out + i,
                   apply_binary(load_bf16(a + i), load_bf16(b + i), op));
    for (; i < count; ++i) {
        const float left = tensor_bf16_to_float(a[i]);
        const float right = tensor_bf16_to_float(b[i]);
        float result = left;
        switch (op) {
            case TENSOR_ADD: result = left + right; break;
            case TENSOR_SUB: result = left - right; break;
            case TENSOR_MUL: result = left * right; break;
            case TENSOR_DIV: result = left / right; break;
        }
        out[i] = tensor_float_to_bf16(result);
    }
}

void scale_f16(const std::uint16_t *a, float factor, std::uint16_t *out,
               std::size_t count) {
    const float32x4_t scale = vdupq_n_f32(factor);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const uint16x8_t packed = vld1q_u16(a + i);
        const float32x4_t values0 =
            vcvt_f32_f16(vreinterpret_f16_u16(vget_low_u16(packed)));
        const float32x4_t values1 =
            vcvt_f32_f16(vreinterpret_f16_u16(vget_high_u16(packed)));
        vst1q_u16(out + i,
                  vreinterpretq_u16_f16(
                      vcombine_f16(vcvt_f16_f32(vmulq_f32(values0, scale)),
                                   vcvt_f16_f32(
                                       vmulq_f32(values1, scale)))));
    }
    for (; i < count; ++i)
        out[i] = tensor_float_to_half(tensor_half_to_float(a[i]) * factor);
}

void scale_bf16(const std::uint16_t *a, float factor, std::uint16_t *out,
                std::size_t count) {
    const float32x4_t scale = vdupq_n_f32(factor);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        store_bf16(out + i, vmulq_f32(load_bf16(a + i), scale));
    for (; i < count; ++i)
        out[i] = tensor_float_to_bf16(tensor_bf16_to_float(a[i]) * factor);
}

double horizontal_sum_f32(float32x4_t values) {
    const float64x2_t low = vcvt_f64_f32(vget_low_f32(values));
    const float64x2_t high = vcvt_f64_f32(vget_high_f32(values));
    const float64x2_t total = vaddq_f64(low, high);
    return vgetq_lane_f64(total, 0) + vgetq_lane_f64(total, 1);
}

double sum_f16(const std::uint16_t *a, std::size_t count) {
    double sum = 0.0;
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const uint16x8_t packed = vld1q_u16(a + i);
        sum += horizontal_sum_f32(
            vcvt_f32_f16(vreinterpret_f16_u16(vget_low_u16(packed))));
        sum += horizontal_sum_f32(
            vcvt_f32_f16(vreinterpret_f16_u16(vget_high_u16(packed))));
    }
    for (; i < count; ++i)
        sum += static_cast<double>(tensor_half_to_float(a[i]));
    return sum;
}

double sum_bf16(const std::uint16_t *a, std::size_t count) {
    double sum = 0.0;
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        sum += horizontal_sum_f32(load_bf16(a + i));
    for (; i < count; ++i)
        sum += static_cast<double>(tensor_bf16_to_float(a[i]));
    return sum;
}

double min_f16(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float32x4_t acc = vdupq_n_f32(tensor_half_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        acc = vminq_f32(acc, vcvt_f32_f16(vreinterpret_f16_u16(
                                  vld1_u16(a + i))));
    float lanes[4];
    vst1q_f32(lanes, acc);
    double result = static_cast<double>(tensor_half_to_float(a[0]));
    for (float value : lanes)
        result = std::fmin(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmin(
            result, static_cast<double>(tensor_half_to_float(a[i])));
    return result;
}

double max_f16(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float32x4_t acc = vdupq_n_f32(tensor_half_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        acc = vmaxq_f32(acc, vcvt_f32_f16(vreinterpret_f16_u16(
                                  vld1_u16(a + i))));
    float lanes[4];
    vst1q_f32(lanes, acc);
    double result = static_cast<double>(tensor_half_to_float(a[0]));
    for (float value : lanes)
        result = std::fmax(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmax(
            result, static_cast<double>(tensor_half_to_float(a[i])));
    return result;
}

double min_bf16(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float32x4_t acc = vdupq_n_f32(tensor_bf16_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        acc = vminq_f32(acc, load_bf16(a + i));
    float lanes[4];
    vst1q_f32(lanes, acc);
    double result = static_cast<double>(tensor_bf16_to_float(a[0]));
    for (float value : lanes)
        result = std::fmin(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmin(
            result, static_cast<double>(tensor_bf16_to_float(a[i])));
    return result;
}

double max_bf16(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    float32x4_t acc = vdupq_n_f32(tensor_bf16_to_float(a[0]));
    std::size_t i = 1;
    for (; i + 4 <= count; i += 4)
        acc = vmaxq_f32(acc, load_bf16(a + i));
    float lanes[4];
    vst1q_f32(lanes, acc);
    double result = static_cast<double>(tensor_bf16_to_float(a[0]));
    for (float value : lanes)
        result = std::fmax(result, static_cast<double>(value));
    for (; i < count; ++i)
        result = std::fmax(
            result, static_cast<double>(tensor_bf16_to_float(a[i])));
    return result;
}

std::uint64_t sum_u8(const std::uint8_t *a, std::size_t count) {
    uint64x2_t low = vdupq_n_u64(0);
    uint64x2_t high = vdupq_n_u64(0);
    std::size_t i = 0;
    for (; i + 16 <= count; i += 16) {
        const uint32x4_t pairs = vpaddlq_u16(
            vpaddlq_u8(vld1q_u8(a + i)));
        low = vaddw_u32(low, vget_low_u32(pairs));
        high = vaddw_u32(high, vget_high_u32(pairs));
    }
    std::uint64_t total = vgetq_lane_u64(low, 0) + vgetq_lane_u64(low, 1) +
                          vgetq_lane_u64(high, 0) + vgetq_lane_u64(high, 1);
    for (; i < count; ++i)
        total += a[i];
    return total;
}

std::uint64_t sum_u16(const std::uint16_t *a, std::size_t count) {
    uint64x2_t low = vdupq_n_u64(0);
    uint64x2_t high = vdupq_n_u64(0);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const uint32x4_t pairs = vpaddlq_u16(vld1q_u16(a + i));
        low = vaddw_u32(low, vget_low_u32(pairs));
        high = vaddw_u32(high, vget_high_u32(pairs));
    }
    std::uint64_t total = vgetq_lane_u64(low, 0) + vgetq_lane_u64(low, 1) +
                          vgetq_lane_u64(high, 0) + vgetq_lane_u64(high, 1);
    for (; i < count; ++i)
        total += a[i];
    return total;
}

std::uint64_t sum_u32(const std::uint32_t *a, std::size_t count) {
    uint64x2_t low = vdupq_n_u64(0);
    uint64x2_t high = vdupq_n_u64(0);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        const uint32x4_t values = vld1q_u32(a + i);
        low = vaddw_u32(low, vget_low_u32(values));
        high = vaddw_u32(high, vget_high_u32(values));
    }
    std::uint64_t total = vgetq_lane_u64(low, 0) + vgetq_lane_u64(low, 1) +
                          vgetq_lane_u64(high, 0) + vgetq_lane_u64(high, 1);
    for (; i < count; ++i)
        total += a[i];
    return total;
}

std::uint64_t min_u8(const std::uint8_t *a, std::size_t count) {
    if (count == 0)
        return 0;
    uint8x16_t accumulator = vdupq_n_u8(0xFF);
    std::size_t i = 0;
    for (; i + 16 <= count; i += 16)
        accumulator = vminq_u8(accumulator, vld1q_u8(a + i));
    std::uint8_t lanes[16];
    vst1q_u8(lanes, accumulator);
    std::uint64_t result = 0xFF;
    for (std::uint8_t lane : lanes)
        result = std::min<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::min<std::uint64_t>(result, a[i]);
    return result;
}

std::uint64_t max_u8(const std::uint8_t *a, std::size_t count) {
    if (count == 0)
        return 0;
    uint8x16_t accumulator = vdupq_n_u8(0);
    std::size_t i = 0;
    for (; i + 16 <= count; i += 16)
        accumulator = vmaxq_u8(accumulator, vld1q_u8(a + i));
    std::uint8_t lanes[16];
    vst1q_u8(lanes, accumulator);
    std::uint64_t result = 0;
    for (std::uint8_t lane : lanes)
        result = std::max<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::max<std::uint64_t>(result, a[i]);
    return result;
}

std::uint64_t min_u16(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0;
    uint16x8_t accumulator = vdupq_n_u16(0xFFFF);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        accumulator = vminq_u16(accumulator, vld1q_u16(a + i));
    std::uint16_t lanes[8];
    vst1q_u16(lanes, accumulator);
    std::uint64_t result = 0xFFFF;
    for (std::uint16_t lane : lanes)
        result = std::min<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::min<std::uint64_t>(result, a[i]);
    return result;
}

std::uint64_t max_u16(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0;
    uint16x8_t accumulator = vdupq_n_u16(0);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8)
        accumulator = vmaxq_u16(accumulator, vld1q_u16(a + i));
    std::uint16_t lanes[8];
    vst1q_u16(lanes, accumulator);
    std::uint64_t result = 0;
    for (std::uint16_t lane : lanes)
        result = std::max<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::max<std::uint64_t>(result, a[i]);
    return result;
}

std::uint64_t min_u32(const std::uint32_t *a, std::size_t count) {
    if (count == 0)
        return 0;
    uint32x4_t accumulator = vdupq_n_u32(0xFFFFFFFFu);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        accumulator = vminq_u32(accumulator, vld1q_u32(a + i));
    std::uint32_t lanes[4];
    vst1q_u32(lanes, accumulator);
    std::uint64_t result = 0xFFFFFFFFu;
    for (std::uint32_t lane : lanes)
        result = std::min<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::min<std::uint64_t>(result, a[i]);
    return result;
}

std::uint64_t max_u32(const std::uint32_t *a, std::size_t count) {
    if (count == 0)
        return 0;
    uint32x4_t accumulator = vdupq_n_u32(0);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4)
        accumulator = vmaxq_u32(accumulator, vld1q_u32(a + i));
    std::uint32_t lanes[4];
    vst1q_u32(lanes, accumulator);
    std::uint64_t result = 0;
    for (std::uint32_t lane : lanes)
        result = std::max<std::uint64_t>(result, lane);
    for (; i < count; ++i)
        result = std::max<std::uint64_t>(result, a[i]);
    return result;
}

void matmul_u8(const std::uint8_t *a, const std::uint8_t *b,
               std::int32_t *out, std::size_t m, std::size_t k,
               std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        std::size_t j = 0;
        for (; j + 16 <= n; j += 16) {
            uint32x4_t acc0 = vdupq_n_u32(0);
            uint32x4_t acc1 = vdupq_n_u32(0);
            uint32x4_t acc2 = vdupq_n_u32(0);
            uint32x4_t acc3 = vdupq_n_u32(0);
            for (std::size_t p = 0; p < k; ++p) {
                const uint16x8_t a16 =
                    vdupq_n_u16(a[i * k + p]);
                const uint8x16_t bytes = vld1q_u8(b + p * n + j);
                const uint16x8_t product0 = vmulq_u16(a16, vmovl_u8(
                    vget_low_u8(bytes)));
                const uint16x8_t product1 = vmulq_u16(a16, vmovl_high_u8(
                    bytes));
                acc0 = vaddq_u32(acc0, vmovl_u16(vget_low_u16(product0)));
                acc1 = vaddq_u32(acc1, vmovl_high_u16(product0));
                acc2 = vaddq_u32(acc2, vmovl_u16(vget_low_u16(product1)));
                acc3 = vaddq_u32(acc3, vmovl_high_u16(product1));
            }
            vst1q_u32(reinterpret_cast<std::uint32_t *>(out + i * n + j),
                      acc0);
            vst1q_u32(
                reinterpret_cast<std::uint32_t *>(out + i * n + j + 4), acc1);
            vst1q_u32(
                reinterpret_cast<std::uint32_t *>(out + i * n + j + 8), acc2);
            vst1q_u32(
                reinterpret_cast<std::uint32_t *>(out + i * n + j + 12), acc3);
        }
        for (; j + 8 <= n; j += 8) {
            uint32x4_t acc0 = vdupq_n_u32(0);
            uint32x4_t acc1 = vdupq_n_u32(0);
            for (std::size_t p = 0; p < k; ++p) {
                const uint16x8_t a16 = vdupq_n_u16(a[i * k + p]);
                const uint8x8_t bytes = vld1_u8(b + p * n + j);
                const uint16x8_t product = vmulq_u16(a16, vmovl_u8(bytes));
                acc0 = vaddq_u32(acc0, vmovl_u16(vget_low_u16(product)));
                acc1 = vaddq_u32(acc1, vmovl_high_u16(product));
            }
            vst1q_u32(reinterpret_cast<std::uint32_t *>(out + i * n + j),
                      acc0);
            vst1q_u32(
                reinterpret_cast<std::uint32_t *>(out + i * n + j + 4), acc1);
        }
        for (; j < n; ++j) {
            std::int32_t sum = 0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<std::int32_t>(a[i * k + p]) *
                       static_cast<std::int32_t>(b[p * n + j]);
            out[i * n + j] = sum;
        }
    }
}

#endif // SKI_TENSOR_NEON


void matmul_u8_scalar(const std::uint8_t *a, const std::uint8_t *b,
                      std::int32_t *out, std::size_t m, std::size_t k,
                      std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            std::int32_t sum = 0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<std::int32_t>(a[i * k + p]) *
                       static_cast<std::int32_t>(b[p * n + j]);
            out[i * n + j] = sum;
        }
    }
}

template <typename T>
std::uint64_t sum_unsigned_scalar(const T *a, std::size_t count) {
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < count; ++i)
        total += a[i];
    return total;
}

template <typename T>
std::uint64_t min_unsigned_scalar(const T *a, std::size_t count) {
    if (count == 0)
        return 0;
    T best = a[0];
    for (std::size_t i = 1; i < count; ++i)
        if (a[i] < best)
            best = a[i];
    return best;
}

template <typename T>
std::uint64_t max_unsigned_scalar(const T *a, std::size_t count) {
    if (count == 0)
        return 0;
    T best = a[0];
    for (std::size_t i = 1; i < count; ++i)
        if (a[i] > best)
            best = a[i];
    return best;
}

void matmul_i8_scalar(const std::int8_t *a, const std::int8_t *b,
                      std::int32_t *out, std::size_t m, std::size_t k,
                      std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            std::int32_t sum = 0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<std::int32_t>(a[i * k + p]) *
                       static_cast<std::int32_t>(b[p * n + j]);
            out[i * n + j] = sum;
        }
    }
}

void matmul_f16_scalar(const std::uint16_t *a, const std::uint16_t *b,
                       std::uint16_t *out, std::size_t m, std::size_t k,
                       std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            double sum = 0.0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<double>(tensor_half_to_float(a[i * k + p])) *
                       static_cast<double>(tensor_half_to_float(b[p * n + j]));
            out[i * n + j] = tensor_float_to_half(static_cast<float>(sum));
        }
    }
}

void matmul_bf16_scalar(const std::uint16_t *a, const std::uint16_t *b,
                        std::uint16_t *out, std::size_t m, std::size_t k,
                        std::size_t n) {
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            double sum = 0.0;
            for (std::size_t p = 0; p < k; ++p)
                sum += static_cast<double>(tensor_bf16_to_float(a[i * k + p])) *
                       static_cast<double>(tensor_bf16_to_float(b[p * n + j]));
            out[i * n + j] = tensor_float_to_bf16(static_cast<float>(sum));
        }
    }
}

float apply_binary_scalar(float left, float right, int op) {
    switch (op) {
        case TENSOR_ADD: return left + right;
        case TENSOR_SUB: return left - right;
        case TENSOR_MUL: return left * right;
        case TENSOR_DIV: return left / right;
    }
    return left;
}

void binary_f16_scalar(const std::uint16_t *a, const std::uint16_t *b,
                       std::uint16_t *out, std::size_t count, int op) {
    for (std::size_t i = 0; i < count; ++i)
        out[i] = tensor_float_to_half(apply_binary_scalar(
            tensor_half_to_float(a[i]), tensor_half_to_float(b[i]), op));
}

void binary_bf16_scalar(const std::uint16_t *a, const std::uint16_t *b,
                        std::uint16_t *out, std::size_t count, int op) {
    for (std::size_t i = 0; i < count; ++i)
        out[i] = tensor_float_to_bf16(apply_binary_scalar(
            tensor_bf16_to_float(a[i]), tensor_bf16_to_float(b[i]), op));
}

void scale_f16_scalar(const std::uint16_t *a, float factor,
                      std::uint16_t *out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i)
        out[i] = tensor_float_to_half(tensor_half_to_float(a[i]) * factor);
}

void scale_bf16_scalar(const std::uint16_t *a, float factor,
                       std::uint16_t *out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i)
        out[i] = tensor_float_to_bf16(tensor_bf16_to_float(a[i]) * factor);
}

double sum_f16_scalar(const std::uint16_t *a, std::size_t count) {
    double sum = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        sum += static_cast<double>(tensor_half_to_float(a[i]));
    return sum;
}

double sum_bf16_scalar(const std::uint16_t *a, std::size_t count) {
    double sum = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        sum += static_cast<double>(tensor_bf16_to_float(a[i]));
    return sum;
}

double min_f16_scalar(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    double result = static_cast<double>(tensor_half_to_float(a[0]));
    for (std::size_t i = 1; i < count; ++i)
        result = std::fmin(
            result, static_cast<double>(tensor_half_to_float(a[i])));
    return result;
}

double max_f16_scalar(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    double result = static_cast<double>(tensor_half_to_float(a[0]));
    for (std::size_t i = 1; i < count; ++i)
        result = std::fmax(
            result, static_cast<double>(tensor_half_to_float(a[i])));
    return result;
}

double min_bf16_scalar(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    double result = static_cast<double>(tensor_bf16_to_float(a[0]));
    for (std::size_t i = 1; i < count; ++i)
        result = std::fmin(
            result, static_cast<double>(tensor_bf16_to_float(a[i])));
    return result;
}

double max_bf16_scalar(const std::uint16_t *a, std::size_t count) {
    if (count == 0)
        return 0.0;
    double result = static_cast<double>(tensor_bf16_to_float(a[0]));
    for (std::size_t i = 1; i < count; ++i)
        result = std::fmax(
            result, static_cast<double>(tensor_bf16_to_float(a[i])));
    return result;
}

} // namespace

bool tensor_simd_avx2_enabled() {
#if SKI_TENSOR_AVX2
    const char *level = std::getenv("SKI_SIMD_LEVEL");
    if (level && std::strcmp(level, "scalar") == 0)
        return false;
    if (level && std::strcmp(level, "avx2") == 0)
        return avx2_available();
    return avx2_available();
#elif SKI_TENSOR_NEON
    const char *level = std::getenv("SKI_SIMD_LEVEL");
    if (level && std::strcmp(level, "scalar") == 0)
        return false;
    return true;
#else
    return false;
#endif
}

namespace {

#if SKI_TENSOR_AVX2
bool simd_kernels_available() { return tensor_simd_avx2_enabled(); }
bool simd_f16_available() {
    return tensor_simd_avx2_enabled() && f16c_available();
}
bool simd_fma_available() {
    return tensor_simd_avx2_enabled() && fma_available();
}
#elif SKI_TENSOR_NEON
bool simd_kernels_available() { return tensor_simd_avx2_enabled(); }
bool simd_f16_available() { return tensor_simd_avx2_enabled(); }
bool simd_fma_available() { return tensor_simd_avx2_enabled(); }
#else
bool simd_kernels_available() { return false; }
bool simd_f16_available() { return false; }
bool simd_fma_available() { return false; }
#endif

} // namespace

void tensor_simd_add_f32(const float *a, const float *b, float *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    add_f32(a, b, out, count);
#else
    tensor_kernel_binary_f32(a, b, out, count, TENSOR_ADD);
#endif
}
void tensor_simd_add_f64(const double *a, const double *b, double *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    add_f64(a, b, out, count);
#else
    tensor_kernel_binary_f64(a, b, out, count, TENSOR_ADD);
#endif
}
void tensor_simd_sub_f32(const float *a, const float *b, float *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    sub_f32(a, b, out, count);
#else
    tensor_kernel_binary_f32(a, b, out, count, TENSOR_SUB);
#endif
}
void tensor_simd_sub_f64(const double *a, const double *b, double *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    sub_f64(a, b, out, count);
#else
    tensor_kernel_binary_f64(a, b, out, count, TENSOR_SUB);
#endif
}
void tensor_simd_mul_f32(const float *a, const float *b, float *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    mul_f32(a, b, out, count);
#else
    tensor_kernel_binary_f32(a, b, out, count, TENSOR_MUL);
#endif
}
void tensor_simd_mul_f64(const double *a, const double *b, double *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    mul_f64(a, b, out, count);
#else
    tensor_kernel_binary_f64(a, b, out, count, TENSOR_MUL);
#endif
}
void tensor_simd_div_f32(const float *a, const float *b, float *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    div_f32(a, b, out, count);
#else
    tensor_kernel_binary_f32(a, b, out, count, TENSOR_DIV);
#endif
}
void tensor_simd_div_f64(const double *a, const double *b, double *out,
                         std::size_t count) {
#if SKI_TENSOR_SIMD
    div_f64(a, b, out, count);
#else
    tensor_kernel_binary_f64(a, b, out, count, TENSOR_DIV);
#endif
}
void tensor_simd_scale_f32(const float *a, float factor, float *out,
                           std::size_t count) {
#if SKI_TENSOR_SIMD
    scale_f32(a, factor, out, count);
#else
    tensor_kernel_scale_f32(a, factor, out, count);
#endif
}
void tensor_simd_scale_f64(const double *a, double factor, double *out,
                           std::size_t count) {
#if SKI_TENSOR_SIMD
    scale_f64(a, factor, out, count);
#else
    tensor_kernel_scale_f64(a, factor, out, count);
#endif
}

double tensor_simd_sum_f32(const float *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    return sum_f32(a, count);
#else
    return tensor_kernel_sum_f32(a, count);
#endif
}
double tensor_simd_sum_f64(const double *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    return sum_f64(a, count);
#else
    return tensor_kernel_sum_f64(a, count);
#endif
}
double tensor_simd_min_f32(const float *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    return min_f32(a, count);
#else
    return tensor_kernel_min_f32(a, count);
#endif
}
double tensor_simd_min_f64(const double *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    return min_f64(a, count);
#else
    return tensor_kernel_min_f64(a, count);
#endif
}
double tensor_simd_max_f32(const float *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    return max_f32(a, count);
#else
    return tensor_kernel_max_f32(a, count);
#endif
}
double tensor_simd_max_f64(const double *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    return max_f64(a, count);
#else
    return tensor_kernel_max_f64(a, count);
#endif
}
void tensor_simd_matmul_f32(const float *a, const float *b, float *out,
                            std::size_t m, std::size_t k, std::size_t n) {
#if SKI_TENSOR_SIMD
    matmul_f32(a, b, out, m, k, n);
#else
    tensor_kernel_matmul_f32(a, b, out, m, k, n);
#endif
}
void tensor_simd_matmul_f64(const double *a, const double *b, double *out,
                            std::size_t m, std::size_t k, std::size_t n) {
#if SKI_TENSOR_SIMD
    matmul_f64(a, b, out, m, k, n);
#else
    tensor_kernel_matmul_f64(a, b, out, m, k, n);
#endif
}


std::uint64_t tensor_simd_sum_u8(const std::uint8_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return sum_u8(a, count);
#endif
    return sum_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_sum_u16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return sum_u16(a, count);
#endif
    return sum_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_sum_u32(const std::uint32_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return sum_u32(a, count);
#endif
    return sum_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_min_u8(const std::uint8_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return min_u8(a, count);
#endif
    return min_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_min_u16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return min_u16(a, count);
#endif
    return min_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_min_u32(const std::uint32_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return min_u32(a, count);
#endif
    return min_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_max_u8(const std::uint8_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return max_u8(a, count);
#endif
    return max_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_max_u16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return max_u16(a, count);
#endif
    return max_unsigned_scalar(a, count);
}
std::uint64_t tensor_simd_max_u32(const std::uint32_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available())
        return max_u32(a, count);
#endif
    return max_unsigned_scalar(a, count);
}

void tensor_simd_matmul_u8(const std::uint8_t *a, const std::uint8_t *b,
                           std::int32_t *out, std::size_t m, std::size_t k,
                           std::size_t n) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available()) {
        matmul_u8(a, b, out, m, k, n);
        return;
    }
#endif
    matmul_u8_scalar(a, b, out, m, k, n);
}

void tensor_simd_matmul_i8(const std::int8_t *a, const std::int8_t *b,
                           std::int32_t *out, std::size_t m, std::size_t k,
                           std::size_t n) {
#if SKI_TENSOR_SIMD
    if (simd_kernels_available()) {
        matmul_i8(a, b, out, m, k, n);
        return;
    }
#endif
    matmul_i8_scalar(a, b, out, m, k, n);
}

void tensor_simd_matmul_f16(const std::uint16_t *a, const std::uint16_t *b,
                            std::uint16_t *out, std::size_t m, std::size_t k,
                            std::size_t n) {
#if SKI_TENSOR_SIMD
    if (simd_f16_available()) {
        matmul_f16(a, b, out, m, k, n);
        return;
    }
#endif
    matmul_f16_scalar(a, b, out, m, k, n);
}

void tensor_simd_matmul_bf16(const std::uint16_t *a,
                             const std::uint16_t *b, std::uint16_t *out,
                             std::size_t m, std::size_t k, std::size_t n) {
#if SKI_TENSOR_SIMD
    if (simd_fma_available()) {
        matmul_bf16(a, b, out, m, k, n);
        return;
    }
#endif
    matmul_bf16_scalar(a, b, out, m, k, n);
}

void tensor_simd_binary_f16(const std::uint16_t *a, const std::uint16_t *b,
                            std::uint16_t *out, std::size_t count, int op) {
#if SKI_TENSOR_SIMD
    if (simd_f16_available()) {
        binary_f16(a, b, out, count, op);
        return;
    }
#endif
    binary_f16_scalar(a, b, out, count, op);
}

void tensor_simd_binary_bf16(const std::uint16_t *a, const std::uint16_t *b,
                             std::uint16_t *out, std::size_t count, int op) {
#if SKI_TENSOR_SIMD
    if (simd_fma_available()) {
        binary_bf16(a, b, out, count, op);
        return;
    }
#endif
    binary_bf16_scalar(a, b, out, count, op);
}

void tensor_simd_scale_f16(const std::uint16_t *a, float factor,
                           std::uint16_t *out, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_f16_available()) {
        scale_f16(a, factor, out, count);
        return;
    }
#endif
    scale_f16_scalar(a, factor, out, count);
}

void tensor_simd_scale_bf16(const std::uint16_t *a, float factor,
                            std::uint16_t *out, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_fma_available()) {
        scale_bf16(a, factor, out, count);
        return;
    }
#endif
    scale_bf16_scalar(a, factor, out, count);
}

double tensor_simd_sum_f16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_f16_available())
        return sum_f16(a, count);
#endif
    return sum_f16_scalar(a, count);
}

double tensor_simd_sum_bf16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_fma_available())
        return sum_bf16(a, count);
#endif
    return sum_bf16_scalar(a, count);
}

double tensor_simd_min_f16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_f16_available())
        return min_f16(a, count);
#endif
    return min_f16_scalar(a, count);
}

double tensor_simd_max_f16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_f16_available())
        return max_f16(a, count);
#endif
    return max_f16_scalar(a, count);
}

double tensor_simd_min_bf16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_fma_available())
        return min_bf16(a, count);
#endif
    return min_bf16_scalar(a, count);
}

double tensor_simd_max_bf16(const std::uint16_t *a, std::size_t count) {
#if SKI_TENSOR_SIMD
    if (simd_fma_available())
        return max_bf16(a, count);
#endif
    return max_bf16_scalar(a, count);
}
