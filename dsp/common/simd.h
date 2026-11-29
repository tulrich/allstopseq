#ifndef EVERYTHINGEQ_DSP_COMMON_SIMD_H_
#define EVERYTHINGEQ_DSP_COMMON_SIMD_H_

// Two doubles processed together: the left and right channels of a stereo
// filter.  NEON on ARM64, SSE2 on x86-64, plain doubles elsewhere.  Only
// what the filters need.

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define EEQ_SIMD_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define EEQ_SIMD_SSE2 1
#endif

namespace eeq {

struct F64x2 {
#if EEQ_SIMD_NEON
  float64x2_t v;
  F64x2() : v(vdupq_n_f64(0.0)) {}
  explicit F64x2(float64x2_t x) : v(x) {}
  F64x2(double a) : v(vdupq_n_f64(a)) {}  // NOLINT: broadcast.
  F64x2(double a, double b) : v{a, b} {}
  double operator[](int i) const { return i == 0 ? vgetq_lane_f64(v, 0)
                                                 : vgetq_lane_f64(v, 1); }
  void set(int i, double x) {
    v = i == 0 ? vsetq_lane_f64(x, v, 0) : vsetq_lane_f64(x, v, 1);
  }
  friend F64x2 operator+(F64x2 a, F64x2 b) { return F64x2(vaddq_f64(a.v, b.v)); }
  friend F64x2 operator-(F64x2 a, F64x2 b) { return F64x2(vsubq_f64(a.v, b.v)); }
  friend F64x2 operator*(F64x2 a, F64x2 b) { return F64x2(vmulq_f64(a.v, b.v)); }
  friend F64x2 operator/(F64x2 a, F64x2 b) { return F64x2(vdivq_f64(a.v, b.v)); }
#elif EEQ_SIMD_SSE2
  __m128d v;
  F64x2() : v(_mm_setzero_pd()) {}
  explicit F64x2(__m128d x) : v(x) {}
  F64x2(double a) : v(_mm_set1_pd(a)) {}  // NOLINT: broadcast.
  F64x2(double a, double b) : v(_mm_set_pd(b, a)) {}
  double operator[](int i) const {
    return i == 0 ? _mm_cvtsd_f64(v) : _mm_cvtsd_f64(_mm_unpackhi_pd(v, v));
  }
  void set(int i, double x) {
    v = i == 0 ? _mm_move_sd(v, _mm_set_sd(x))
               : _mm_unpacklo_pd(v, _mm_set_sd(x));
  }
  friend F64x2 operator+(F64x2 a, F64x2 b) { return F64x2(_mm_add_pd(a.v, b.v)); }
  friend F64x2 operator-(F64x2 a, F64x2 b) { return F64x2(_mm_sub_pd(a.v, b.v)); }
  friend F64x2 operator*(F64x2 a, F64x2 b) { return F64x2(_mm_mul_pd(a.v, b.v)); }
  friend F64x2 operator/(F64x2 a, F64x2 b) { return F64x2(_mm_div_pd(a.v, b.v)); }
#else
  double v[2];
  F64x2() : v{0.0, 0.0} {}
  F64x2(double a) : v{a, a} {}  // NOLINT: broadcast.
  F64x2(double a, double b) : v{a, b} {}
  double operator[](int i) const { return v[i]; }
  void set(int i, double x) { v[i] = x; }
  friend F64x2 operator+(F64x2 a, F64x2 b) { return {a.v[0] + b.v[0], a.v[1] + b.v[1]}; }
  friend F64x2 operator-(F64x2 a, F64x2 b) { return {a.v[0] - b.v[0], a.v[1] - b.v[1]}; }
  friend F64x2 operator*(F64x2 a, F64x2 b) { return {a.v[0] * b.v[0], a.v[1] * b.v[1]}; }
  friend F64x2 operator/(F64x2 a, F64x2 b) { return {a.v[0] / b.v[0], a.v[1] / b.v[1]}; }
#endif
  F64x2& operator+=(F64x2 b) { return *this = *this + b; }
  F64x2& operator-=(F64x2 b) { return *this = *this - b; }
  F64x2& operator*=(F64x2 b) { return *this = *this * b; }
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_DSP_COMMON_SIMD_H_
