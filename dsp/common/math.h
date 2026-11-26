#ifndef EVERYTHINGEQ_DSP_COMMON_MATH_H_
#define EVERYTHINGEQ_DSP_COMMON_MATH_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace eeq {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kLn2 = 0.69314718055994530942;
inline constexpr double kButterworthQ = 0.70710678118654752440;

inline double DbToGain(double db) { return std::pow(10.0, db / 20.0); }
inline double GainToDb(double g) {
  return 20.0 * std::log10(std::max(g, 1e-30));
}

// Clamp a frequency into the range the SVF designs handle well.
inline double ClampFreq(double hz, double sample_rate) {
  return std::clamp(hz, 5.0, 0.49 * sample_rate);
}

// log2(x) for a positive, normal x, within 2e-9 of std::log2 and without
// a library call: the exponent from the bits, then an atanh series on the
// mantissa (reduced to [sqrt(1/2), sqrt(2))).  For per-sample levels.
inline double FastLog2(double x) {
  uint64_t bits;
  std::memcpy(&bits, &x, sizeof bits);
  int e = static_cast<int>((bits >> 52) & 0x7ff) - 1023;
  bits = (bits & 0x000fffffffffffffull) | 0x3ff0000000000000ull;
  double m;
  std::memcpy(&m, &bits, sizeof m);
  if (m > 1.41421356237309504880) m *= 0.5, ++e;
  const double s = (m - 1.0) / (m + 1.0), s2 = s * s;
  const double ln_m =
      2.0 * s *
      (1.0 + s2 * (1.0 / 3.0 +
                   s2 * (1.0 / 5.0 + s2 * (1.0 / 7.0 + s2 * (1.0 / 9.0)))));
  return e + ln_m * (1.0 / kLn2);
}

// 10 log10(power) by FastLog2.
inline double FastPowerToDb(double power) {
  return (10.0 * kLn2 / 2.30258509299404568402) * FastLog2(power);
}

// One-pole smoothing coefficient for a time constant in seconds.
inline double OnePoleCoeff(double tau_seconds, double sample_rate) {
  if (tau_seconds <= 0.0) return 1.0;
  return 1.0 - std::exp(-1.0 / (tau_seconds * sample_rate));
}

}  // namespace eeq

#endif  // EVERYTHINGEQ_DSP_COMMON_MATH_H_
