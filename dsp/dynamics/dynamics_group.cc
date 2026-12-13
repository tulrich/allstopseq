#include "dsp/dynamics/dynamics_group.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "dsp/common/math.h"

namespace eeq {

void DynamicsGroup::Prepare(double sample_rate) {
  fs_ = sample_rate;
  initialized_ = false;
  tracker_.Prepare(fs_);
  spectrum_.Prepare(fs_);
  SetParams(p_);
  Reset();
}

void DynamicsGroup::Reset() {
  sc_.Reset();
  sig_a_.fill(kFloorPower);
  sig_b_.fill(kFloorPower);
  control_.fill(0.0);
  voicing_ = 0.0;
  voicing_hold_ = 0;
  filtered_.fill(0.0);
  hold_.fill(0);
  engaged_.fill(false);
  tracker_.Reset();
  spectrum_.Reset();
  fresh_ = true;
  ResetOver();
}

void DynamicsGroup::ResetOver() {
  // The silent floor, so that bands starting out snap to where it puts them
  // (a gate closed).
  const double floor_db = 10.0 * std::log10(kFloorPower);
  trigger_.fill(floor_db - alpha_ * floor_db);
  for (int ch = 0; ch < kNumChannels; ++ch) {
    engaged_[ch] = false;
    over_[ch] = block_over_[ch] = OverDb(trigger_[ch], teff_, p_.knee_db,
                                         p_.mode, p_.hysteresis_db,
                                         engaged_[ch]);
  }
}

void DynamicsGroup::DesignScFilter(bool snap_now) {
  BandDesign d;
  const double hz = std::clamp(p_.sc_hz, kMinFreq, kMaxFreq);
  const double q = 0.70710678118654752440;  // Butterworth; no resonance.
  switch (p_.sc_filter) {
    case ScFilter::kOff:
      break;
    case ScFilter::kBp:
      d = DesignBand(BandType::kBp, hz, 0.0, q, 0, fs_);
      break;
    case ScFilter::kLp:
      d = DesignBand(BandType::kLp, hz, 0.0, q, 0, fs_);
      break;
    case ScFilter::kHp:
      d = DesignBand(BandType::kHp, hz, 0.0, q, 0, fs_);
      break;
    case ScFilter::kTilt:
      d = DesignShelfTilt(hz, kScTiltDb, fs_);
      break;
    case ScFilter::kKWeight:
      d = DesignKWeighting(fs_);
      break;
  }
  for (int ch = 0; ch < kNumChannels; ++ch) {
    sc_.Apply(ch, d, snap_now ? 1 : kControlBlock);
  }
}

void DynamicsGroup::SetParams(const GroupParams& p) {
  p_ = p;
  // Transient detection measures the fast level against the RMS average
  // (the trigger's alpha = 1, ABOUT.md 3.B); the others the level alone.
  alpha_ = p_.detect == DetectMode::kTransient ? 1.0 : 0.0;
  p_.link = std::clamp(p_.link, 0.0, 1.0);
  p_.knee_db = std::max(p_.knee_db, 0.0);
  coeff_a_ = OnePoleCoeff(kFastTauMs / 1000.0, fs_);
  coeff_b_ =
      OnePoleCoeff(std::clamp(p_.rms_window_ms, 1.0, 400.0) / 1000.0, fs_);
  coeff_attack_ = OnePoleCoeff(std::max(p_.attack_ms, 0.0) / 1000.0, fs_);
  coeff_release_ = OnePoleCoeff(std::max(p_.release_ms, 0.0) / 1000.0, fs_);
  hold_samples_ =
      static_cast<int>(std::lround(std::max(p_.hold_ms, 0.0) * fs_ / 1000.0));
  const double block_s = kControlBlock / fs_;
  block_attack_ =
      1.0 - std::exp(-block_s / std::max(p_.attack_ms / 1000.0, block_s));
  block_release_ =
      1.0 - std::exp(-block_s / std::max(p_.release_ms / 1000.0, block_s));
  hold_blocks_ = hold_samples_ / kControlBlock;
  spectrum_.SetBallistics(p_.attack_ms, p_.release_ms);
  teff_ = alpha_ > 0.0 ? p_.rise_db : p_.threshold_db;
  // 1 / Span; infinite at an infinite ratio (the full range at once).
  inv_span_ = p_.ratio >= kRatioInfinity
                  ? std::numeric_limits<double>::infinity()
                  : std::max(p_.ratio - 1.0, 0.0) / kSpanPerRatio;
  if (fresh_) ResetOver();
  tracker_.set_mode(p_.detect);
  DesignScFilter(!initialized_);
  initialized_ = true;
}

double DynamicsGroup::GainFraction(const GroupParams& p, double over_db,
                                   double range_db) {
  if (range_db == 0.0 || over_db <= 0.0) return 0.0;
  const bool compress = (p.mode == TriggerMode::kAbove) == (range_db < 0.0);
  const double ratio = std::max(p.ratio, 1.0);
  const bool infinite = ratio >= kRatioInfinity;
  const double slope = compress ? (infinite ? 1.0 : 1.0 - 1.0 / ratio)
                                : (infinite ? 1e9 : ratio - 1.0);
  return std::min(slope * over_db / std::abs(range_db), 1.0);
}

double DynamicsGroup::SpectralOver(double hz, Follower& f) const {
  return OverDb(spectrum_.DbAt(hz), teff_, p_.knee_db, p_.mode,
                p_.hysteresis_db, f.engaged);
}

double DynamicsGroup::SpectralPeakOffset(double hz, double range_oct) const {
  const double r = std::abs(range_oct);
  if (r <= 0.0) return 0.0;
  const double peak = spectrum_.PeakHz(hz * std::exp2(-r), hz * std::exp2(r));
  return std::clamp(spectrum_.Presence() * std::log2(peak / hz) / range_oct,
                    -1.0, 1.0);
}

double DynamicsGroup::Follow(double target, Follower& f, bool snap) const {
  if (snap) {
    f.hold = 0;
    return f.d = target;
  }
  // The over grows with the level Above and shrinks with it Below.
  const bool rising = (p_.mode == TriggerMode::kAbove) == (target > f.d);
  if (target != f.d && rising) {
    f.d += block_attack_ * (target - f.d);
    f.hold = hold_blocks_;
  } else if (f.hold > 0) {
    --f.hold;
  } else {
    f.d += block_release_ * (target - f.d);
  }
  return f.d;
}

void DynamicsGroup::Process(double in0, double in1) {
  fresh_ = false;
  const F64x2 filtered = sc_.Process(F64x2(in0, in1)).y;
  filtered_[0] = filtered[0];
  filtered_[1] = filtered[1];
  const double p0 = filtered_[0] * filtered_[0];
  const double p1 = filtered_[1] * filtered_[1];
  const double pmax = std::max(p0, p1);
  const double pw[kNumChannels] = {p0 + p_.link * (pmax - p0),
                                   p1 + p_.link * (pmax - p1)};

  // Pitch and Vowel track; Level and Spectrum use the gain computer.
  const bool tracking = !UsesGainComputer(p_.detect);
  if (tracking) {
    tracker_.Push(0.5 * (filtered_[0] + filtered_[1]));
    // Voicing: Attack toward voiced, then Hold and Release toward not.
    const double target = tracker_.voiced() ? 1.0 : 0.0;
    if (target > voicing_) {
      voicing_ += coeff_attack_ * (target - voicing_);
      voicing_hold_ = hold_samples_;
    } else if (voicing_hold_ > 0) {
      --voicing_hold_;
    } else {
      voicing_ += coeff_release_ * (target - voicing_);
    }
  }
  if (spectral()) spectrum_.Process(0.5 * (filtered_[0] + filtered_[1]));

  // Linked channels usually carry identical state: compute it once.
  const bool same = pw[0] == pw[1] && sig_a_[0] == sig_a_[1] &&
                    sig_b_[0] == sig_b_[1] && control_[0] == control_[1] &&
                    hold_[0] == hold_[1] && engaged_[0] == engaged_[1] &&
                    block_over_[0] == block_over_[1];
  for (int ch = 0; ch < (same ? 1 : kNumChannels); ++ch) {
    sig_a_[ch] += coeff_a_ * (pw[ch] - sig_a_[ch]);
    sig_b_[ch] += coeff_b_ * (pw[ch] - sig_b_[ch]);
    const double a_db = FastPowerToDb(std::max(sig_a_[ch], kFloorPower));
    // The slow average only counts in Transient.
    trigger_[ch] =
        alpha_ == 0.0
            ? a_db
            : a_db - FastPowerToDb(std::max(sig_b_[ch], kFloorPower));

    double& d = control_[ch];
    if (tracking) {
      // Glide toward the tracked value: Attack upward, Release downward.
      const double target = tracker_.value();
      d += (target >= d ? coeff_attack_ : coeff_release_) * (target - d);
      meter_.trigger_min = std::min(meter_.trigger_min, trigger_[ch]);
      meter_.trigger_max = std::max(meter_.trigger_max, trigger_[ch]);
      meter_.control_max = std::max(meter_.control_max, d);
      continue;
    }
    const double over = OverDb(trigger_[ch], teff_, p_.knee_db, p_.mode,
                               p_.hysteresis_db, engaged_[ch]);
    over_[ch] = over;
    block_over_[ch] = p_.mode == TriggerMode::kAbove
                          ? std::max(block_over_[ch], over)
                          : std::min(block_over_[ch], over);
    const double target = Sweep(over);
    // Attack while the level rises: the over grows Above, shrinks Below.
    if (target != d && (p_.mode == TriggerMode::kAbove) == (target > d)) {
      d += coeff_attack_ * (target - d);
      hold_[ch] = hold_samples_;
    } else if (hold_[ch] > 0) {
      --hold_[ch];
    } else {
      d += coeff_release_ * (target - d);
    }
    meter_.trigger_min = std::min(meter_.trigger_min, trigger_[ch]);
    meter_.trigger_max = std::max(meter_.trigger_max, trigger_[ch]);
    meter_.control_max = std::max(meter_.control_max, d);
  }
  if (same) {
    sig_a_[1] = sig_a_[0], sig_b_[1] = sig_b_[0];
    trigger_[1] = trigger_[0], control_[1] = control_[0];
    over_[1] = over_[0], block_over_[1] = block_over_[0];
    hold_[1] = hold_[0], engaged_[1] = engaged_[0];
  }
  meter_.valid = true;
}

}  // namespace eeq
