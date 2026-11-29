#ifndef EVERYTHINGEQ_DSP_SVF_SVF_H_
#define EVERYTHINGEQ_DSP_SVF_SVF_H_

#include <algorithm>
#include <cmath>
#include <complex>

#include "dsp/common/simd.h"

namespace eeq {

// Coefficients of one linear trapezoidal (TPT/ZDF) state variable filter
// cell, following Andrew Simper's "SvfLinearTrapOptimised2" formulation.
//
// The cell computes v1 (band) and v2 (low) from the input v0; the output is
// the linear mix  m0*v0 + m1*v1 + m2*v2.  Every filter shape is a choice of
// (g, k, m0, m1, m2), so the state stays meaningful while coefficients move.
//
// The digital response equals the analog prototype
//     H(p) = m0 + (m1*p + m2) / (p^2 + k*p + 1),   p = j*tan(pi*f/fs) / g
// exactly (trapezoidal integration == bilinear transform).
struct SvfCoeffs {
  double g = 0.0;   // tan(pi * fc / fs)
  double k = 2.0;   // damping, 1/Q
  double m0 = 1.0;  // input mix
  double m1 = 0.0;  // band mix
  double m2 = 0.0;  // low mix

  static SvfCoeffs Identity() { return {}; }
};

enum class SvfShape {
  kLowPass,
  kHighPass,
  kLowPass1,  // First order (6 dB/oct); Q is ignored.
  kHighPass1,
  kBandPass,  // unit gain at the center frequency
  kNotch,
  kAllPass,
  kBell,
  kLowShelf,
  kHighShelf,
};

// Design a single cell.  gain_db is used by Bell / LowShelf / HighShelf only.
// Bells and shelves are matched to their analog prototypes (no cramping
// near Nyquist); BandPass and Notch Q values are prewarped so the digital
// bandwidth (in octaves) matches the requested Q near Nyquist.
SvfCoeffs DesignSvf(SvfShape shape, double freq_hz, double q, double gain_db,
                    double sample_rate);

// Raw coefficient constructor (no prewarp); used for fixed designs such as
// the ITU-R BS.1770 K-weighting stages.
SvfCoeffs MakeSvf(double freq_hz, double k, double m0, double m1, double m2,
                  double sample_rate);

// Exact complex frequency response of a cell at freq_hz.
std::complex<double> SvfResponse(const SvfCoeffs& c, double freq_hz,
                                 double sample_rate);

// The same in two steps, for many cells at one frequency: the prewarped
// frequency, then each cell's response there (in real arithmetic, which is
// much faster than std::complex division).
inline double SvfWarp(double freq_hz, double sample_rate) {
  return std::tan(3.14159265358979323846 *
                  std::min(freq_hz, 0.4999 * sample_rate) / sample_rate);
}
inline std::complex<double> SvfResponseWarped(const SvfCoeffs& c, double w) {
  // m0 + (m1 p + m2) / (p^2 + k p + 1) at p = i w / g.
  const double y = w / c.g;
  const double dr = 1.0 - y * y, di = c.k * y;
  const double nr = c.m2, ni = c.m1 * y;
  const double inv = 1.0 / (dr * dr + di * di);
  return {c.m0 + (nr * dr + ni * di) * inv, (ni * dr - nr * di) * inv};
}
// a * b without std::complex's checks for infinities.
inline std::complex<double> MulComplex(std::complex<double> a,
                                       std::complex<double> b) {
  return {a.real() * b.real() - a.imag() * b.imag(),
          a.real() * b.imag() + a.imag() * b.real()};
}

// Convert a filter Q into bandwidth in octaves and back (RBJ convention).
double QToOctaves(double q);
double OctavesToQ(double octaves);

// Q that, used in the bilinear (trapezoidal) design at freq_hz, gives the
// digital bandwidth an analog filter of quality q would have.
double PrewarpQ(double q, double freq_hz, double sample_rate);

// One channel of an SVF cell, with per-sample linear coefficient ramps.
class SvfCell {
 public:
  struct Outputs {
    double low;
    double band;
    double high;
  };

  void Reset() { ic1eq_ = ic2eq_ = 0.0; }

  // Jump to coefficients immediately (no ramp).
  void Snap(const SvfCoeffs& c);

  // Ramp linearly to target over ramp_samples (>= 1).
  void SetTarget(const SvfCoeffs& c, int ramp_samples);

  const SvfCoeffs& target() const { return target_; }

  // Process one sample through the mix.  The output is d_ * v0 plus a part
  // from the state alone, so in a cascade each cell adds one multiply-add
  // to the input's path (the state updates run alongside).
  double Process(double v0) {
    if (remaining_ > 0) AdvanceRamp();
    // v1 = a2 v0 + s1 and v2 = a3 v0 + s2 (Tick, expanded).
    const double s1 = a1_ * ic1eq_ - a2_ * ic2eq_;
    const double s2 = ic2eq_ + a2_ * ic1eq_ - a3_ * ic2eq_;
    const double out = d_ * v0 + (cur_.m1 * s1 + cur_.m2 * s2);
    const double v1 = a2_ * v0 + s1;
    const double v2 = a3_ * v0 + s2;
    ic1eq_ = 2.0 * v1 - ic1eq_;
    ic2eq_ = 2.0 * v2 - ic2eq_;
    return out;
  }

  // Advance the state and return the raw low/band/high outputs.  The mix
  // coefficients are ignored (but still ramped).
  Outputs Tick(double v0) {
    if (remaining_ > 0) AdvanceRamp();
    const double v3 = v0 - ic2eq_;
    const double v1 = a1_ * ic1eq_ + a2_ * v3;
    const double v2 = ic2eq_ + a2_ * ic1eq_ + a3_ * v3;
    ic1eq_ = 2.0 * v1 - ic1eq_;
    ic2eq_ = 2.0 * v2 - ic2eq_;
    return {v2, v1, v0 - cur_.k * v1 - v2};
  }

 private:
  void AdvanceRamp() {
    if (--remaining_ == 0) {
      cur_ = target_;
    } else {
      cur_.g += step_.g;
      cur_.k += step_.k;
      cur_.m0 += step_.m0;
      cur_.m1 += step_.m1;
      cur_.m2 += step_.m2;
    }
    UpdateDerived();
  }
  void UpdateDerived() {
    a1_ = 1.0 / (1.0 + cur_.g * (cur_.g + cur_.k));
    a2_ = cur_.g * a1_;
    a3_ = cur_.g * a2_;
    d_ = cur_.m0 + cur_.m1 * a2_ + cur_.m2 * a3_;
  }

  SvfCoeffs cur_;
  SvfCoeffs target_;
  SvfCoeffs step_;
  int remaining_ = 0;
  double a1_ = 1.0, a2_ = 0.0, a3_ = 0.0;
  double d_ = 1.0;  // Direct feedthrough: m0 + m1 a2 + m2 a3.
  double ic1eq_ = 0.0, ic2eq_ = 0.0;
};

// SvfCell for both channels at once (two SIMD lanes), each with its own
// coefficients.  A ramp set on either lane restarts both lanes' ramps over
// the new length (a lane already at its target stays there).
class StereoSvfCell {
 public:
  struct Outputs {
    F64x2 low;
    F64x2 band;
    F64x2 high;
  };

  void Reset() { ic1eq_ = ic2eq_ = F64x2(0.0); }
  void ResetLane(int lane) {
    ic1eq_.set(lane, 0.0);
    ic2eq_.set(lane, 0.0);
  }
  void Snap(int lane, const SvfCoeffs& c);
  void SetTarget(int lane, const SvfCoeffs& c, int ramp_samples);
  const SvfCoeffs& target(int lane) const { return target_[lane]; }

  // As SvfCell::Process.
  F64x2 Process(F64x2 v0) {
    if (remaining_ > 0) AdvanceRamp();
    const F64x2 s1 = a1_ * ic1eq_ - a2_ * ic2eq_;
    const F64x2 s2 = ic2eq_ + a2_ * ic1eq_ - a3_ * ic2eq_;
    const F64x2 out = d_ * v0 + (m1_ * s1 + m2_ * s2);
    const F64x2 v1 = a2_ * v0 + s1;
    const F64x2 v2 = a3_ * v0 + s2;
    ic1eq_ = F64x2(2.0) * v1 - ic1eq_;
    ic2eq_ = F64x2(2.0) * v2 - ic2eq_;
    return out;
  }

  // As SvfCell::Tick.
  Outputs Tick(F64x2 v0) {
    if (remaining_ > 0) AdvanceRamp();
    const F64x2 v3 = v0 - ic2eq_;
    const F64x2 v1 = a1_ * ic1eq_ + a2_ * v3;
    const F64x2 v2 = ic2eq_ + a2_ * ic1eq_ + a3_ * v3;
    ic1eq_ = F64x2(2.0) * v1 - ic1eq_;
    ic2eq_ = F64x2(2.0) * v2 - ic2eq_;
    return {v2, v1, v0 - k_ * v1 - v2};
  }

 private:
  void AdvanceRamp() {
    if (--remaining_ == 0) {
      SetCurrent(target_[0], target_[1]);
    } else {
      g_ += step_g_;
      k_ += step_k_;
      m0_ += step_m0_;
      m1_ += step_m1_;
      m2_ += step_m2_;
    }
    UpdateDerived();
  }
  void SetCurrent(const SvfCoeffs& l, const SvfCoeffs& r) {
    g_ = F64x2(l.g, r.g);
    k_ = F64x2(l.k, r.k);
    m0_ = F64x2(l.m0, r.m0);
    m1_ = F64x2(l.m1, r.m1);
    m2_ = F64x2(l.m2, r.m2);
  }
  SvfCoeffs Current(int lane) const {
    SvfCoeffs c;
    c.g = g_[lane], c.k = k_[lane];
    c.m0 = m0_[lane], c.m1 = m1_[lane], c.m2 = m2_[lane];
    return c;
  }
  void UpdateDerived() {
    a1_ = F64x2(1.0) / (F64x2(1.0) + g_ * (g_ + k_));
    a2_ = g_ * a1_;
    a3_ = g_ * a2_;
    d_ = m0_ + m1_ * a2_ + m2_ * a3_;
  }

  // Current coefficients, per lane.
  // Identity until set: SvfCoeffs{}.
  F64x2 g_{0.0}, k_{2.0}, m0_{1.0}, m1_{0.0}, m2_{0.0};
  F64x2 step_g_, step_k_, step_m0_, step_m1_, step_m2_;
  SvfCoeffs target_[2];
  int remaining_ = 0;
  F64x2 a1_{1.0}, a2_{0.0}, a3_{0.0};
  F64x2 d_{1.0};
  F64x2 ic1eq_, ic2eq_;
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_DSP_SVF_SVF_H_
