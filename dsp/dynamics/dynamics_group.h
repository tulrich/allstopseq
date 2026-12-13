#ifndef ALLSTOPSEQ_DSP_DYNAMICS_DYNAMICS_GROUP_H_
#define ALLSTOPSEQ_DSP_DYNAMICS_DYNAMICS_GROUP_H_

#include <algorithm>
#include <array>

#include "dsp/bands/band_processor.h"
#include "dsp/dynamics/spectral_envelope.h"
#include "dsp/dynamics/tracker.h"
#include "dsp/engine/params.h"

namespace eeq {

// One shared dynamics group (ABOUT.md section 3.B):
//   SC filter -> x^2 -> stereo link -> sigA / sigB one-pole envelopes (dB)
//   -> trigger (Level: sigA; Transient: sigA - sigB) -> soft-knee "over"
//   (dB past the Threshold, or the Rise in Transient)
// per channel.  Gain-target bands map the over through the group's Ratio
// (GainFraction) and smooth it with its attack/hold/release themselves (a
// Follower each, per control block), so each stops at its own Dyn Range.
// The group's own control signal D in [0, 1] is the Span sweep (Sweep; the
// Span follows from the Ratio),
// smoothed per sample, for the other targets.  Attack applies while the
// level rises and Release while it falls, in either Mode.
// With Detect = Vowel or Pitch, the conditioned input (mono) feeds a Tracker
// instead and D follows its estimate through the attack/release smoothing;
// Gain targets follow its voicing (voicing()) instead.
// With Detect = Spectrum, it also feeds a SpectralEnvelope, which each
// subscribing band reads at its own frequency (SpectralOver,
// SpectralPeakOffset), smoothed per band by a Follower.
class DynamicsGroup {
 public:
  static constexpr double kFastTauMs = 1.0;    // sigA (D5)
  static constexpr double kFloorPower = 1e-7;  // -70 dB
  // SC "Tilt" filter: +6 dB high-minus-low.
  static constexpr double kScTiltDb = 6.0;

  void Prepare(double sample_rate);
  void Reset();
  void SetParams(const GroupParams& p);

  // Feed one stereo detector-input sample (before the group SC filter).
  void Process(double in0, double in1);

  // Extremes since the last TakeMeter() call, over both channels: for
  // detector displays that must not miss short transients.
  struct Meter {
    double trigger_min = 0.0;
    double trigger_max = 0.0;
    double control_max = 0.0;
    bool valid = false;  // False if no samples were processed.
    // Vowel / Pitch: the tracker's latest estimate (held when unvoiced).
    double tracked = 0.0;
    bool voiced = false;
  };
  Meter TakeMeter() {
    Meter m = meter_;
    m.tracked = tracker_.value();
    m.voiced = tracker_.voiced();
    meter_ = Meter{1e9, -1e9, 0.0, false};
    return m;
  }

  // Per-band smoothing state (gain targets, and Spectrum groups' readings).
  struct Follower {
    double d = 0.0;
    int hold = 0;
    bool engaged = false;  // For a Spectrum reading's Hysteresis.
  };

  double control(int ch) const { return control_[ch]; }
  // Vowel and Pitch: whether the input is voiced (1) or not (unvoiced, or
  // silent: 0), smoothed with Attack, Hold and Release.  Gain targets of a
  // tracking group follow it (D24).
  double voicing() const { return voicing_; }
  // Soft-knee dB past the threshold, latest sample.
  double over(int ch) const { return over_[ch]; }
  // The over per channel through the control block since the last call:
  // the loudest reading (Above: the most over; Below: the least), so a
  // short peak isn't missed.
  std::array<double, kNumChannels> TakeBlockOver() {
    const std::array<double, kNumChannels> out = block_over_;
    block_over_ = over_;
    return out;
  }
  double trigger(int ch) const { return trigger_[ch]; }
  double filtered(int ch) const { return filtered_[ch]; }  // SC listen signal
  double effective_threshold() const { return teff_; }
  const Tracker& tracker() const { return tracker_; }
  bool spectral() const { return p_.detect == DetectMode::kSpectrum; }
  const SpectralEnvelope& spectrum() const { return spectrum_; }
  const GroupParams& params() const { return p_; }

  // Spectrum: the over for the envelope's level at hz.  `f` keeps the
  // band's hysteresis state.
  double SpectralOver(double hz, Follower& f) const;
  // Spectrum, for a band at hz with Dyn Target Freq: the move toward the
  // envelope's loudest point within range_oct of hz, as a fraction of
  // range_oct (in [-1, 1]; 0 in silence).
  double SpectralPeakOffset(double hz, double range_oct) const;
  // Advances `f` toward `target` (a fraction, increasing with the over) by
  // one control sub-block with the group's attack, hold and release, or
  // jumps to it if `snap`; returns the new value.
  double Follow(double target, Follower& f, bool snap = false) const;

  // The sweep D for an over: 0 at the threshold, 1 at Span past it (the
  // Span the Ratio gives).
  double Sweep(double over_db) const {
    if (over_db <= 0.0) return 0.0;
    return std::min(over_db * inv_span_, 1.0);
  }
  // A gain-target band's fraction of its Dyn Range for an over: the change
  // follows the Ratio and stops at the range.  Pulling the level toward the
  // threshold (a cut Above, a boost Below) compresses: 1 - 1/Ratio dB per
  // dB.  Pushing it away (a boost Above, a cut Below: an expander or gate)
  // expands: Ratio - 1 dB per dB.
  static double GainFraction(const GroupParams& p, double over_db,
                             double range_db);

  // Soft-knee dB past the threshold (in the Mode's direction): 0 up to half
  // the knee before it, the distance itself from half the knee past it, a
  // quadratic bend between.  Exposed for tests and the UI meter.
  static double OverDb(double trigger_db, double teff_db, double knee_db,
                       TriggerMode mode) {
    const double over = mode == TriggerMode::kAbove ? trigger_db - teff_db
                                                    : teff_db - trigger_db;
    const double half = 0.5 * std::max(knee_db, 0.0);
    if (over <= -half) return 0.0;
    if (over >= half) return over;
    return (over + half) * (over + half) / (4.0 * half);
  }
  // With hysteresis: while `engaged` (the trigger has crossed the
  // threshold), the threshold moves hysteresis_db back, so the trigger has
  // to fall that far past it to release.  Updates `engaged`.
  static double OverDb(double trigger_db, double teff_db, double knee_db,
                       TriggerMode mode, double hysteresis_db, bool& engaged) {
    // Moving the trigger is moving the threshold the other way.
    const double back = engaged ? std::max(hysteresis_db, 0.0) : 0.0;
    const double shifted =
        mode == TriggerMode::kAbove ? trigger_db + back : trigger_db - back;
    const double over =
        mode == TriggerMode::kAbove ? shifted - teff_db : teff_db - shifted;
    engaged = over > 0.0;
    return OverDb(shifted, teff_db, knee_db, mode);
  }

 private:
  void DesignScFilter(bool snap_now);
  void ResetOver();

  double fs_ = 48000.0;
  GroupParams p_{};
  bool initialized_ = false;
  StereoBandProcessor sc_;  // The SC filter, both channels.
  double coeff_a_ = 1.0, coeff_b_ = 1.0, coeff_attack_ = 1.0,
         coeff_release_ = 1.0;
  int hold_samples_ = 0;
  // Per control sub-block, for SpectralFollowers.
  double block_attack_ = 1.0, block_release_ = 1.0;
  int hold_blocks_ = 0;
  double teff_ = 0.0;
  double alpha_ = 0.0;  // 1 in Transient: the trigger less the RMS average.
  double inv_span_ = 0.0;
  // Since Reset, no sample processed: the over reads the silent floor.
  bool fresh_ = true;

  std::array<double, kNumChannels> sig_a_{}, sig_b_{}, control_{}, trigger_{},
      filtered_{}, over_{}, block_over_{};
  std::array<int, kNumChannels> hold_{};
  std::array<bool, kNumChannels> engaged_{};
  Tracker tracker_;
  double voicing_ = 0.0;
  int voicing_hold_ = 0;
  SpectralEnvelope spectrum_;
  Meter meter_{1e9, -1e9, 0.0, false};
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_DSP_DYNAMICS_DYNAMICS_GROUP_H_
