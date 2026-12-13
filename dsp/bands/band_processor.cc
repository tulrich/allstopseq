#include "dsp/bands/band_processor.h"

#include <algorithm>
#include <cmath>

#include "dsp/bands/vowel.h"
#include "dsp/common/math.h"

namespace eeq {
namespace {

bool HasGain(BandType t) {
  switch (t) {
    case BandType::kPeak:
    case BandType::kLowShelf:
    case BandType::kHighShelf:
    case BandType::kBandShelf:
    case BandType::kBp:
    case BandType::kGain:
    case BandType::kTilt:
    case BandType::kFletcherMunson:
    case BandType::kVowel:
    case BandType::kVintageLow:
    case BandType::kVintageHigh:
    case BandType::kComb:
    case BandType::kVocoder:
    case BandType::kMatch:
      return true;
    default:
      return false;
  }
}

bool HasFreq(BandType t) {
  switch (t) {
    case BandType::kOff:
    case BandType::kGain:
    case BandType::kFletcherMunson:
    case BandType::kVowel:
      return false;
    default:
      return true;
  }
}

}  // namespace

double GainScaleFor(BandType type, double global_scale) {
  return HasGain(type) ? global_scale : 1.0;
}

namespace {

// Adds one assignment's modulation; returns its gain change in dB.
double ApplyModulation(BandType type, DynTarget target, double mod,
                       ResolvedBand& rb) {
  if (mod == 0.0) return 0.0;
  if (type == BandType::kMatch) {
    // Gain moves its level; Shape its amount (%).
    if (target == DynTarget::kGain) rb.makeup_db += mod;
    if (target == DynTarget::kShape) rb.y += mod;
    if (target == DynTarget::kFreq) rb.x *= std::exp2(mod);
    return 0.0;
  }
  switch (target) {
    case DynTarget::kGain:
      // LP and HP have no gain of their own: Gain moves their level (in a
      // split, ducking that side).  A Notch's Gain fills it in (D25).
      if (type == BandType::kLp || type == BandType::kHp) {
        rb.makeup_db += mod;
        return 0.0;
      }
      if (HasGain(type) || type == BandType::kNotch) {
        rb.y += mod;
        return mod;
      }
      break;
    case DynTarget::kFreq:
      if (HasFreq(type)) {
        rb.x *= std::exp2(mod);
      } else if (type == BandType::kVowel) {
        rb.z *= std::exp2(mod);
      }
      break;
    case DynTarget::kMorph:
      if (type == BandType::kVowel) rb.x += mod;
      if (type == BandType::kBandShelf || type == BandType::kTilt) {
        rb.z += mod;  // Width, octaves.
      }
      break;
    case DynTarget::kShape:
      break;  // The engine applies a Vocoder's shape.
  }
  return 0.0;
}

}  // namespace

double BandCenterHz(const BandParams& bp) {
  switch (bp.type) {
    case BandType::kVowel:
      return VowelFormants(bp.x).hz[1] * bp.z;  // F2.
    case BandType::kVocoder:
    case BandType::kMatch:
      return 1000.0 * bp.x;  // Its Shift, about the middle of the bank.
    default:
      return HasFreq(bp.type) ? bp.x : 1000.0;
  }
}

ResolvedBand ResolveBand(const BandParams& bp, double control_a,
                         double control_b, double global_scale) {
  // Global Scale is a gain scale: it multiplies the static gain and the
  // Gain-target ranges, but leaves Freq and Morph alone so pitch and vowel
  // tracking stay in tune.
  auto scaled = [&](DynTarget target, double range) {
    return IsGainTarget(target) ? range * global_scale : range;
  };
  ResolvedBand rb;
  rb.x = bp.x, rb.y = bp.y, rb.z = bp.z, rb.option = bp.option;
  rb.y *= GainScaleFor(bp.type, global_scale);
  // A Notch has no static gain; a Gain assignment fills it in from full
  // depth.
  if (bp.type == BandType::kNotch) rb.y = 0.0;
  // The Vintage attenuation is a gain too.
  if (bp.type == BandType::kVintageLow || bp.type == BandType::kVintageHigh) {
    rb.z *= global_scale;
  }
  const double gain_mod =
      ApplyModulation(bp.type, bp.dyn_target,
                      control_a * scaled(bp.dyn_target, bp.dyn_range), rb) +
      ApplyModulation(bp.type, bp.dyn_b_target,
                      control_b * scaled(bp.dyn_b_target, bp.dyn_b_range), rb);
  if (gain_mod != 0.0 && HasDynMakeup(bp.type)) {
    rb.makeup_db = -gain_mod * bp.dyn_makeup;
  }
  return rb;
}

BandDesign DesignResolvedBand(BandType type, const ResolvedBand& rb,
                              double fs) {
  BandDesign d = DesignBand(type, rb.x, rb.y, rb.z, rb.option, fs);
  if (rb.makeup_db != 0.0 && (d.topology == BandTopology::kSerial ||
                              d.topology == BandTopology::kCrossover)) {
    d.post_gain *= DbToGain(rb.makeup_db);
  }
  return d;
}

void BandProcessor::Reset() {
  for (SvfCell& c : cells_) c.Reset();
  if (comb_buf_) std::fill(comb_buf_, comb_buf_ + comb_mask_ + 1, 0.0);
  comb_w_ = 0;
}

void BandProcessor::Apply(const BandDesign& d, int ramp_samples) {
  const bool comb = d.topology == BandTopology::kComb;
  const bool structural = d.topology != topology_ ||
                          d.num_cells != num_cells_ ||
                          d.crossover_high != crossover_high_ ||
                          (comb && d.comb_sign != comb_sign_);
  if (comb) {
    comb_d_target_ = d.comb_delay;
    comb_slew_ = d.comb_slew;
    comb_sign_ = d.comb_sign;
  }
  if (structural) {
    topology_ = d.topology;
    num_cells_ = d.num_cells;
    crossover_high_ = d.crossover_high;
    Reset();
    for (int i = 0; i < num_cells_; ++i) cells_[i].Snap(d.cells[i]);
    post_.Snap(d.post_gain);
    comb_d_ = comb_d_target_;
    comb_g_.Snap(d.comb_g);
    comb_dry_.Snap(d.comb_dry);
    comb_wet_.Snap(d.comb_wet);
    return;
  }
  comb_g_.SetTarget(d.comb_g, ramp_samples);
  comb_dry_.SetTarget(d.comb_dry, ramp_samples);
  comb_wet_.SetTarget(d.comb_wet, ramp_samples);
  for (int i = 0; i < num_cells_; ++i)
    cells_[i].SetTarget(d.cells[i], ramp_samples);
  post_.SetTarget(d.post_gain, ramp_samples);
}

BandOutput BandProcessor::Process(double x) {
  switch (topology_) {
    case BandTopology::kPassthrough:
      return {x, 0.0};
    case BandTopology::kSerial: {
      double v = x;
      for (int i = 0; i < num_cells_; ++i) v = cells_[i].Process(v);
      return {v * post_.Next(), 0.0};
    }
    case BandTopology::kCrossover: {
      const SvfCell::Outputs s = cells_[0].Tick(x);
      const double low = cells_[1].Tick(s.low).low;
      const double high = cells_[2].Tick(s.high).high;
      // The band's own side takes its level (a Gain assignment); the
      // complement passes.
      const double p = post_.Next();
      return crossover_high_ ? BandOutput{high * p, low}
                             : BandOutput{low * p, high};
    }
    case BandTopology::kComb: {
      if (!comb_buf_) return {x, 0.0};
      // The delay glides to its target, so a jump in f0 bends rather than
      // clicks.
      comb_d_ += comb_slew_ * (comb_d_target_ - comb_d_);
      const double c = x + comb_sign_ * comb_g_.Next() * ReadComb(comb_d_);
      comb_buf_[comb_w_] = c;
      comb_w_ = (comb_w_ + 1) & comb_mask_;
      return {comb_dry_.Next() * x + comb_wet_.Next() * c, 0.0};
    }
  }
  return {x, 0.0};
}

// c[n - delay] by 4-point Lagrange interpolation (delay >= 2), with
// c[n - 1] at comb_w_ - 1.
double BandProcessor::ReadComb(double delay) const {
  const int i = static_cast<int>(delay);
  const double f = delay - i;
  auto at = [&](int k) { return comb_buf_[(comb_w_ - k) & comb_mask_]; };
  const double ym1 = at(i - 1), y0 = at(i), y1 = at(i + 1), y2 = at(i + 2);
  return -f * (f - 1.0) * (f - 2.0) / 6.0 * ym1 +
         (f + 1.0) * (f - 1.0) * (f - 2.0) / 2.0 * y0 -
         (f + 1.0) * f * (f - 2.0) / 2.0 * y1 +
         (f + 1.0) * f * (f - 1.0) / 6.0 * y2;
}

void StereoBandProcessor::ResetLane(int lane) {
  for (StereoSvfCell& c : cells_) c.ResetLane(lane);
  if (comb_buf_[lane]) {
    std::fill(comb_buf_[lane], comb_buf_[lane] + comb_mask_ + 1, 0.0);
  }
}

void StereoBandProcessor::Reset() {
  for (int lane = 0; lane < kNumChannels; ++lane) ResetLane(lane);
  comb_w_ = 0;
}

void StereoBandProcessor::Apply(int lane, const BandDesign& d,
                                int ramp_samples) {
  const bool comb = d.topology == BandTopology::kComb;
  if (comb) {
    comb_d_target_[lane] = d.comb_delay;
    comb_slew_[lane] = d.comb_slew;
  }
  if (d.topology != topology_ || d.crossover_high != crossover_high_ ||
      (comb && d.comb_sign != comb_sign_)) {
    // A new topology: both lanes restart, the other one passing until its
    // own design arrives.
    topology_ = d.topology;
    crossover_high_ = d.crossover_high;
    comb_sign_ = d.comb_sign;
    Reset();
    for (StereoSvfCell& c : cells_) {
      for (int l = 0; l < kNumChannels; ++l) c.Snap(l, SvfCoeffs::Identity());
    }
    lane_cells_.fill(0);
    lane_ready_.fill(false);
    num_cells_ = 0;
    for (int l = 0; l < kNumChannels; ++l) {
      post_[l].Snap(1.0);
      comb_g_[l].Snap(0.0);
      comb_dry_[l].Snap(1.0);
      comb_wet_[l].Snap(0.0);
      comb_d_[l] = comb_d_target_[l];
    }
  }
  if (d.num_cells != lane_cells_[lane] || !lane_ready_[lane]) {
    lane_ready_[lane] = true;
    ResetLane(lane);
    const int old_max = num_cells_;
    lane_cells_[lane] = d.num_cells;
    num_cells_ = std::max(lane_cells_[0], lane_cells_[1]);
    for (int i = 0; i < num_cells_; ++i) {
      cells_[i].Snap(lane, i < d.num_cells ? d.cells[i] : SvfCoeffs::Identity());
    }
    // Cells the other lane gains here pass its signal unchanged.
    for (int i = old_max; i < num_cells_; ++i) {
      cells_[i].Snap(1 - lane, SvfCoeffs::Identity());
    }
    post_[lane].Snap(d.post_gain);
    comb_d_[lane] = comb_d_target_[lane];
    comb_g_[lane].Snap(d.comb_g);
    comb_dry_[lane].Snap(d.comb_dry);
    comb_wet_[lane].Snap(d.comb_wet);
    return;
  }
  comb_g_[lane].SetTarget(d.comb_g, ramp_samples);
  comb_dry_[lane].SetTarget(d.comb_dry, ramp_samples);
  comb_wet_[lane].SetTarget(d.comb_wet, ramp_samples);
  for (int i = 0; i < d.num_cells; ++i) {
    cells_[i].SetTarget(lane, d.cells[i], ramp_samples);
  }
  post_[lane].SetTarget(d.post_gain, ramp_samples);
}

StereoBandOutput StereoBandProcessor::Process(F64x2 x) {
  switch (topology_) {
    case BandTopology::kPassthrough:
      return {x, F64x2(0.0)};
    case BandTopology::kSerial: {
      F64x2 v = x;
      for (int i = 0; i < num_cells_; ++i) v = cells_[i].Process(v);
      return {v * F64x2(post_[0].Next(), post_[1].Next()), F64x2(0.0)};
    }
    case BandTopology::kCrossover: {
      const StereoSvfCell::Outputs s = cells_[0].Tick(x);
      const F64x2 low = cells_[1].Tick(s.low).low;
      const F64x2 high = cells_[2].Tick(s.high).high;
      const F64x2 p(post_[0].Next(), post_[1].Next());
      return crossover_high_ ? StereoBandOutput{high * p, low}
                             : StereoBandOutput{low * p, high};
    }
    case BandTopology::kComb: {
      if (!comb_buf_[0] || !comb_buf_[1]) return {x, F64x2(0.0)};
      F64x2 y;
      for (int lane = 0; lane < kNumChannels; ++lane) {
        // The delay glides to its target, so a jump in f0 bends rather
        // than clicks.
        comb_d_[lane] += comb_slew_[lane] * (comb_d_target_[lane] - comb_d_[lane]);
        const double c = x[lane] + comb_sign_ * comb_g_[lane].Next() *
                                       ReadComb(lane, comb_d_[lane]);
        comb_buf_[lane][comb_w_] = c;
        y.set(lane, comb_dry_[lane].Next() * x[lane] + comb_wet_[lane].Next() * c);
      }
      comb_w_ = (comb_w_ + 1) & comb_mask_;
      return {y, F64x2(0.0)};
    }
  }
  return {x, F64x2(0.0)};
}

// As BandProcessor::ReadComb, on lane's delay line.
double StereoBandProcessor::ReadComb(int lane, double delay) const {
  const int i = static_cast<int>(delay);
  const double f = delay - i;
  const double* buf = comb_buf_[lane];
  auto at = [&](int k) { return buf[(comb_w_ - k) & comb_mask_]; };
  const double ym1 = at(i - 1), y0 = at(i), y1 = at(i + 1), y2 = at(i + 2);
  return -f * (f - 1.0) * (f - 2.0) / 6.0 * ym1 +
         (f + 1.0) * (f - 1.0) * (f - 2.0) / 2.0 * y0 -
         (f + 1.0) * f * (f - 2.0) / 2.0 * y1 +
         (f + 1.0) * f * (f - 1.0) / 6.0 * y2;
}

void BandSlot::Prepare(double sample_rate) {
  fs_ = sample_rate;
  initialized_ = false;
  int size = 1;
  while (size < fs_ / kCombMinHz + 8) size *= 2;
  for (int ch = 0; ch < kNumChannels; ++ch) {
    comb_buf_[ch].assign(static_cast<size_t>(size), 0.0);
  }
  cur_ = FreshProcessor();
  prev_ = FreshProcessor();
  Reset();
}

void BandSlot::Reset() {
  cur_.Reset();
  prev_.Reset();
  fade_ = 0;
}


bool BandSlot::Changed(const ResolvedBand& a, const ResolvedBand& b) {
  auto rel = [](double u, double v) {
    return std::abs(u - v) > 1e-4 * std::max(std::abs(u), 1e-3);
  };
  return rel(a.x, b.x) || std::abs(a.y - b.y) > 0.005 || rel(a.z, b.z) ||
         a.option != b.option || std::abs(a.makeup_db - b.makeup_db) > 0.005;
}

namespace {

// Whether a design passes its input exactly (to within rounding): a 0 dB
// bell or shelf, or no cells at all.
bool IsFlat(const BandDesign& d) {
  if (d.topology == BandTopology::kPassthrough) return true;
  if (d.topology != BandTopology::kSerial) return false;
  constexpr double kEps = 1e-9;  // -180 dB: rounding in the matched designs.
  if (std::abs(d.post_gain - 1.0) > kEps) return false;
  for (int i = 0; i < d.num_cells; ++i) {
    const SvfCoeffs& c = d.cells[i];
    if (std::abs(c.m0 - 1.0) > kEps || std::abs(c.m1) > kEps ||
        std::abs(c.m2) > kEps) {
      return false;
    }
  }
  return true;
}

}  // namespace

void BandSlot::Wake(bool snap_now) {
  idle_ = false;
  flat_updates_ = 0;
  prev_ = FreshProcessor();  // Passes its input.
  cur_ = FreshProcessor();
  for (int ch = 0; ch < kNumChannels; ++ch) cur_.Apply(ch, design_[ch], 1);
  fade_ = snap_now ? 0 : kFadeSamples;
}

void BandSlot::Update(BandType type,
                      const std::array<ResolvedBand, kNumChannels>& p,
                      bool snap_now, bool may_idle) {
  const bool type_changed = initialized_ && type != type_;
  std::array<bool, kNumChannels> changed{};
  for (int ch = 0; ch < kNumChannels; ++ch) {
    if (initialized_ && !type_changed && !Changed(p[ch], last_[ch])) continue;
    last_[ch] = p[ch];
    KeepDesign(ch, DesignResolvedBand(type, p[ch], fs_));
    changed[ch] = true;
  }
  type_ = type;
  initialized_ = true;
  const bool flat = may_idle && IsFlat(design_[0]) && IsFlat(design_[1]);
  if (idle_) {
    if (!flat) Wake(snap_now);
    return;
  }
  if (type_changed) {
    prev_ = cur_;
    fade_ = kFadeSamples;
    cur_ = FreshProcessor();
  }
  for (int ch = 0; ch < kNumChannels; ++ch) {
    if (changed[ch]) cur_.Apply(ch, design_[ch], snap_now ? 1 : kControlBlock);
  }
  // Idle once a flat design has been reached (its ramp, one control block,
  // done) and any crossfade is over.
  flat_updates_ = flat && fade_ == 0 ? flat_updates_ + 1 : 0;
  if (flat_updates_ >= 2) idle_ = true;
}

void BandSlot::KeepDesign(int ch, const BandDesign& d) {
  BandDesign& kept = design_[ch];
  const int n = d.num_cells;
  // All but the cells, then only the cells in use.
  kept.topology = d.topology;
  kept.num_cells = n;
  kept.post_gain = d.post_gain;
  kept.crossover_high = d.crossover_high;
  kept.comb_delay = d.comb_delay;
  kept.comb_g = d.comb_g;
  kept.comb_sign = d.comb_sign;
  kept.comb_dry = d.comb_dry;
  kept.comb_wet = d.comb_wet;
  kept.comb_slew = d.comb_slew;
  std::copy(d.cells.begin(), d.cells.begin() + n, kept.cells.begin());
}

StereoBandProcessor BandSlot::FreshProcessor() {
  StereoBandProcessor p;
  if (!comb_buf_[0].empty()) {
    p.SetCombBuffers(comb_buf_[0].data(), comb_buf_[1].data(),
                     static_cast<int>(comb_buf_[0].size()));
  }
  return p;
}

void BandSlot::UpdateDesign(BandType type, const BandDesign& d, bool snap_now) {
  if (idle_) {
    for (int ch = 0; ch < kNumChannels; ++ch) KeepDesign(ch, d);
    type_ = type;
    Wake(snap_now);
    return;
  }
  const bool type_changed = initialized_ && type != type_;
  if (type_changed) {
    prev_ = cur_;
    fade_ = kFadeSamples;
    cur_ = FreshProcessor();
  }
  for (int ch = 0; ch < kNumChannels; ++ch) {
    cur_.Apply(ch, d, snap_now ? 1 : kControlBlock);
    KeepDesign(ch, d);
  }
  type_ = type;
  initialized_ = true;
}

StereoBandOutput BandSlot::ProcessActive(F64x2 x) {
  const StereoBandOutput a = cur_.Process(x);
  if (fade_ == 0) return a;
  const StereoBandOutput b = prev_.Process(x);
  const double t = 1.0 - static_cast<double>(fade_) / kFadeSamples;
  return {F64x2(t) * a.y + F64x2(1.0 - t) * b.y,
          F64x2(t) * a.comp + F64x2(1.0 - t) * b.comp};
}

void DetectorFilter::Reset() {
  for (StereoSvfCell& c : cells_) c.Reset();
}

void DetectorFilter::Apply(const DetectorDesign& d, int ramp_samples) {
  const bool structural = d.num_cells != num_cells_;
  num_cells_ = d.num_cells;
  for (int i = 0; i < num_cells_; ++i) {
    StereoSvfCell& c = cells_[i];
    if (structural) c.Reset();
    for (int ch = 0; ch < kNumChannels; ++ch) {
      if (structural) {
        c.Snap(ch, d.cells[i]);
      } else {
        c.SetTarget(ch, d.cells[i], ramp_samples);
      }
    }
  }
}

}  // namespace eeq
