#include "dsp/engine/engine.h"

#include <algorithm>
#include <cmath>

#include "dsp/common/denormals.h"
#include "dsp/bands/vowel.h"
#include "dsp/common/math.h"

namespace eeq {

namespace {

// A bypassed band is treated as Off so that toggling bypass crossfades.
BandType EffectiveType(const BandParams& bp) {
  return bp.bypass ? BandType::kOff : bp.type;
}

}  // namespace

void Engine::Prepare(double sample_rate) {
  fs_ = sample_rate;
  const int max_delay =
      static_cast<int>(std::ceil(kMaxLookaheadMs * fs_ / 1000.0));
  for (DelayLine& d : delay_) d.Prepare(max_delay);
  for (BandSlot& s : slots_) s.Prepare(fs_);
  for (MatchDesigner& m : match_designers_) m.Prepare(fs_);
  for (VocoderDesigner& v : vocoder_designers_) v.Prepare(fs_);
  for (DynamicsGroup& g : groups_) g.Prepare(fs_);
  PrepareVocoderTables();
  PrepareMatchTables();
  prepared_ = true;
  params_dirty_ = true;
  Reset();
}

void Engine::Reset() {
  for (DelayLine& d : delay_) d.Reset();
  bypass_state_ = params_.global.bypass;
  bypass_mix_.Snap(bypass_state_ ? 1.0 : 0.0);
  output_gain_.Snap(DbToGain(params_.global.output_gain_db));
  idle_bypass_ = false;
  for (DetectorFilter& f : band_detectors_) f.Reset();
  for (DynamicsGroup& g : groups_) g.Reset();
  for (auto& f : followers_) f = {};
  group_activity_.fill(-1.0);
  ResetBands();
}

void Engine::ResetBands() {
  for (BandSlot& s : slots_) s.Reset();
  for (DetectorFilter& f : solo_filters_) f.Reset();
  control_phase_ = 0;
  ApplyStaticDesigns(true);
  ControlUpdate(true);
}

int Engine::BypassFadeSamples() const {
  return std::max(1,
                  static_cast<int>(std::lround(kBypassFadeMs * fs_ / 1000.0)));
}

void Engine::FadeInFromDry() {
  bypass_mix_.Snap(1.0);
  bypass_mix_.SetTarget(bypass_state_ ? 1.0 : 0.0, BypassFadeSamples());
}

void Engine::SetParams(const EngineParams& p) {
  params_ = p;
  params_dirty_ = true;
}

void Engine::ApplyStaticDesigns(bool snap_now) {
  const int ramp = snap_now ? 1 : kControlBlock;
  for (int g = 0; g < kNumGroups; ++g) groups_[g].SetParams(params_.groups[g]);
  for (int b = 0; b < kNumBands; ++b) {
    const BandParams& bp = params_.bands[b];
    const DetectorDesign d = DesignDetector(bp.type, bp.x, bp.z, fs_);
    band_detectors_[b].Apply(d, ramp);
    solo_filters_[b].Apply(d, ramp);
  }
  // Split L/R plays a mono signal, so per-band Chan doesn't apply.
  const bool use_chan = params_.global.output_mode != OutputMode::kSplitLr;
  for (int b = 0; b < kNumBands; ++b) {
    const BandParams& bp = params_.bands[b];
    const Chan chan = use_chan ? bp.chan : Chan::kStereo;
    ChainBand& cb = chain_[b];
    cb.on = EffectiveType(bp) != BandType::kOff;
    cb.ms = chan == Chan::kMid || chan == Chan::kSide;
    cb.both = chan == Chan::kStereo;
    cb.first = chan == Chan::kLeft || chan == Chan::kMid;
    cb.solo = bp.solo && bp.type != BandType::kOff;
    cb.still = true;
    for (int g = 0; g < kNumGroups; ++g) cb.still = cb.still && !SubscribesTo(bp, g);
  }
  still_updates_.fill(0);
  const SplitSide side = SplitSideOf(params_);
  split_xover_band_ = side.crossover;
  split_gain_.SetTarget(side.bands > 0 ? 1.0 : 0.0,
                        snap_now ? 1 : BypassFadeSamples());
  const double la =
      std::clamp(params_.global.lookahead_ms, 0.0, kMaxLookaheadMs);
  latency_ = static_cast<int>(std::lround(la * fs_ / 1000.0));
  output_gain_.SetTarget(DbToGain(params_.global.output_gain_db), ramp);
  if (params_.global.bypass != bypass_state_) {
    bypass_state_ = params_.global.bypass;
    bypass_mix_.SetTarget(bypass_state_ ? 1.0 : 0.0,
                          snap_now ? 1 : BypassFadeSamples());
  }
  params_dirty_ = false;
}

void Engine::ControlUpdate(bool snap_now) {
  const double scale = params_.global.global_scale;
  // Each group's over through the last control block, for Gain targets.
  std::array<std::array<double, kNumChannels>, kNumGroups> over;
  for (int g = 0; g < kNumGroups; ++g) over[g] = groups_[g].TakeBlockOver();
  for (int b = 0; b < kNumBands; ++b) {
    // A still band's design can't change until its settings do.
    constexpr int kSettledUpdates = 3;
    if (chain_[b].still) {
      if (!snap_now && still_updates_[b] >= kSettledUpdates &&
          !slots_[b].IsFading()) {
        band_controls_[b] = {0.0, 0.0};
        continue;
      }
      if (snap_now) still_updates_[b] = 0;
      if (!slots_[b].IsFading()) ++still_updates_[b];
    }
    const BandParams& bp = params_.bands[b];
    const bool ms_chan = bp.chan == Chan::kMid || bp.chan == Chan::kSide;
    const bool mono = params_.global.output_mode == OutputMode::kSplitLr;
    const BandType type = EffectiveType(bp);
    // One assignment's control values.
    auto controls = [&](int slot, int group, DynTarget target, double range) {
      std::array<double, kNumChannels> dyn{};
      if (group < 0 || group >= kNumGroups) return dyn;
      const DynamicsGroup& g = groups_[group];
      auto& f = followers_[b][slot];
      const bool gain = target == DynTarget::kGain;
      if (g.spectral()) {
        // The band's own reading (a Vocoder's Shape reads the whole
        // envelope below; a Match band's Shape sweeps like Morph).
        if (target == DynTarget::kShape && type == BandType::kVocoder) {
          return dyn;
        }
        const double hz = BandCenterHz(bp);
        double t = 0.0;
        if (target == DynTarget::kFreq) {
          t = g.SpectralPeakOffset(hz, range);
        } else {
          const double e = g.SpectralOver(hz, f[0]);
          t = gain ? DynamicsGroup::GainFraction(g.params(), e, range)
                   : g.Sweep(e);
        }
        const double d = g.Follow(t, f[0], snap_now);
        dyn = {d, d};
      } else if (gain && UsesGainComputer(g.params().detect)) {
        // The ratio's change, up to the range, smoothed per band.
        std::array<double, kNumChannels> t{};
        for (int ch = 0; ch < kNumChannels; ++ch) {
          t[ch] = DynamicsGroup::GainFraction(g.params(), over[group][ch],
                                              range);
        }
        if (ms_chan || mono) t[0] = t[1] = 0.5 * (t[0] + t[1]);
        for (int ch = 0; ch < kNumChannels; ++ch) {
          dyn[ch] = g.Follow(t[ch], f[ch], snap_now);
        }
      } else if (gain) {
        // A Vowel or Pitch group: Gain follows whether the input is voiced
        // (D24), the other targets the tracked value.
        dyn = {g.voicing(), g.voicing()};
      } else {
        dyn = {g.control(0), g.control(1)};
        // A Vowel group moves a Freq target with the sung formant (D25).
        if (target == DynTarget::kFreq &&
            g.params().detect == DetectMode::kVowel) {
          for (double& d : dyn) d = VowelF2Control(d);
        }
        if (ms_chan || mono) dyn[0] = dyn[1] = 0.5 * (dyn[0] + dyn[1]);
      }
      // A bypassed band doesn't apply it (but keeps following, so it's
      // current when it comes back).
      group_activity_[group] =
          bp.bypass ? std::max(group_activity_[group], 0.0)
                    : std::max({group_activity_[group], std::abs(dyn[0]),
                                std::abs(dyn[1])});
      return dyn;
    };
    const std::array<double, kNumChannels> dyn_a =
        controls(0, bp.dyn_group, bp.dyn_target, bp.dyn_range);
    const std::array<double, kNumChannels> dyn_b =
        controls(1, bp.dyn_b_group, bp.dyn_b_target, bp.dyn_b_range);
    auto larger = [](const std::array<double, kNumChannels>& d) {
      return std::abs(d[0]) >= std::abs(d[1]) ? d[0] : d[1];
    };
    // What the band applies now: nothing while it's bypassed.
    band_controls_[b] = bp.bypass ? std::array<double, 2>{0.0, 0.0}
                                  : std::array<double, 2>{larger(dyn_a),
                                                          larger(dyn_b)};
    std::array<ResolvedBand, kNumChannels> r{};
    for (int ch = 0; ch < kNumChannels; ++ch) {
      r[ch] = ResolveBand(bp, dyn_a[ch], dyn_b[ch], scale);
    }
    if (type == BandType::kVocoder) {
      // Mono analysis: both channels take the same shape.
      VocoderShape& shape = vocoder_shapes_[b];
      shape.fill(0.0f);
      const auto mode = static_cast<VocoderMode>(bp.option);
      auto add = [&](int group, DynTarget target, double range) {
        if (group < 0 || group >= kNumGroups || target != DynTarget::kShape ||
            !groups_[group].spectral()) {
          return;
        }
        const DynamicsGroup& g = groups_[group];
        AddVocoderShape(g.spectrum(), g.params(), mode, range * scale / 100.0,
                        shape);
      };
      add(bp.dyn_group, bp.dyn_target, bp.dyn_range);
      add(bp.dyn_b_group, bp.dyn_b_target, bp.dyn_b_range);
      const auto range = static_cast<float>(std::max(r[0].z, 0.0));
      for (float& s : shape) s = std::clamp(s, -range, range);
      VocoderDesigner& designer = vocoder_designers_[b];
      if (designer.Update(r[0].x, r[0].y, shape) ||
          slots_[b].type() != type || snap_now) {
        slots_[b].UpdateDesign(type, designer.design(), snap_now);
      }
      continue;
    }
    vocoder_shapes_[b] = VocoderShape{};
    if (type == BandType::kMatch) {
      // One design for both channels (the curve is mono), from their mean
      // controls.
      const ResolvedBand m =
          ResolveBand(bp, 0.5 * (dyn_a[0] + dyn_a[1]),
                      0.5 * (dyn_b[0] + dyn_b[1]), scale);
      const MatchCurve& curve = params_.match[b];
      MatchDesigner& designer = match_designers_[b];
      const bool entering = slots_[b].type() != type || snap_now;
      if (!curve.loaded()) {
        designer.Prepare(fs_);  // Redesign once one is loaded.
        if (entering || slots_[b].design(0).topology !=
                            BandTopology::kPassthrough) {
          slots_[b].UpdateDesign(type, BandDesign{}, snap_now);
        }
      } else if (designer.Update(curve, m.x, m.y, m.z, m.makeup_db) ||
                 entering) {
        slots_[b].UpdateDesign(type, designer.design(), snap_now);
      }
      continue;
    }
    // A band no group moves may idle while it's flat.
    slots_[b].Update(type, r, snap_now, chain_[b].still);
  }
}

void Engine::UpdateGroupActivity() {
  for (int g = 0; g < kNumGroups; ++g) {
    bool active = run_idle_groups_ || params_.groups[g].sc_listen;
    for (int b = 0; b < kNumBands && !active; ++b) {
      active = SubscribesTo(params_.bands[b], g) &&
               params_.bands[b].type != BandType::kOff;
    }
    // An idle group restarts from silence when a band picks it up.
    if (group_active_[g] && !active) groups_[g].Reset();
    group_active_[g] = active;
  }
  any_group_active_ = false;
  for (bool a : group_active_) any_group_active_ = any_group_active_ || a;
}

// Detectors read the undelayed signals.  A band feeding several band-sum
// groups runs its detector filter once per sample.
void Engine::ProcessDetectors(const Frame& dry, const Frame& sc) {
  if (!any_group_active_) return;
  std::array<Frame, kNumBands> band_out;
  std::array<bool, kNumBands> filtered{};
  for (int g = 0; g < kNumGroups; ++g) {
    if (!group_active_[g]) continue;
    Frame d = dry;
    switch (params_.groups[g].input) {
      case DetectorInput::kInternalDry:
        break;
      case DetectorInput::kExternalSc:
        d = sc;
        break;
      case DetectorInput::kInternalBandSum:
        d = {0.0, 0.0};
        for (int b = 0; b < kNumBands; ++b) {
          const BandParams& bp = params_.bands[b];
          if (!SubscribesTo(bp, g) || bp.type == BandType::kOff) continue;
          if (!filtered[b]) {
            const F64x2 y = band_detectors_[b].Process(F64x2(dry[0], dry[1]));
            band_out[b] = {y[0], y[1]};
            filtered[b] = true;
          }
          for (int ch = 0; ch < kNumChannels; ++ch) d[ch] += band_out[b][ch];
        }
        break;
    }
    groups_[g].Process(d[0], d[1]);
  }
}

void Engine::ProcessChain(const Frame& chain_in, Frame& split, Frame& rest,
                          Frame& solo, bool& any_solo) {
  const bool split_mode = params_.global.output_mode != OutputMode::kNormal;
  const double split_gain = split_gain_.Next();
  F64x2 main(chain_in[0], chain_in[1]), xover_comp(0.0);
  F64x2 split_v(0.0), solo_v(0.0);
  any_solo = false;

  for (int b = 0; b < kNumBands; ++b) {
    if (split_mode && b == kSplitBands) {
      // Bands 1..kSplitBands have picked the split side; the rest of the
      // chain shapes what's left.
      split_v = F64x2(split_gain) * main;
      main = split_xover_band_ >= 0 ? xover_comp
                                    : F64x2(chain_in[0], chain_in[1]) - split_v;
    }
    const ChainBand& cb = chain_[b];
    BandSlot& slot = slots_[b];
    if (cb.solo) {
      any_solo = true;
      solo_v += solo_filters_[b].Process(main);
    }
    // Off, or idle (flat: passing its input).
    if (slot.idle() || (!cb.on && !slot.IsFading())) continue;

    // In the band's domain (L/R or M/S); components it doesn't touch pass
    // through, and have no complement.  Both run together (SIMD).
    const F64x2 v = cb.ms ? F64x2(0.5 * (main[0] + main[1]),
                                  0.5 * (main[0] - main[1]))
                          : main;
    const StereoBandOutput o = slot.Process(v);
    slot.Advance();
    F64x2 y = o.y, comp = o.comp;
    if (!cb.both) {
      const int keep = cb.first ? 1 : 0;  // The untouched component.
      y.set(keep, v[keep]);
      comp.set(keep, 0.0);
    }
    if (cb.ms) {
      main = F64x2(y[0] + y[1], y[0] - y[1]);
      comp = F64x2(comp[0] + comp[1], comp[0] - comp[1]);
    } else {
      main = y;
    }
    if (b == split_xover_band_) xover_comp = comp;
  }
  split = {split_v[0], split_v[1]};
  rest = {main[0], main[1]};
  solo = {solo_v[0], solo_v[1]};
}

Engine::Frame Engine::Encode(const Frame& split, const Frame& rest) const {
  switch (params_.global.output_mode) {
    case OutputMode::kNormal:
      return rest;
    case OutputMode::kSplitLr:
      if (params_.global.sum_split) {
        const double sum = split[0] + rest[0];
        return {sum, sum};
      }
      return {split[0], rest[0]};
    case OutputMode::kSplit:
      return split;
    case OutputMode::kResidual:
      return rest;
  }
  return rest;
}

void Engine::Process(const float* const* in, const float* const* sidechain,
                     float* const* out, int num_samples) {
  ScopedNoDenormals no_denormals;
  if (params_dirty_) ApplyStaticDesigns(false);
  UpdateGroupActivity();

  const GlobalParams& gp = params_.global;
  // Split L/R plays the split side and the residual of a mono signal.
  const bool mono = gp.output_mode == OutputMode::kSplitLr;

  // Fully bypassed: pass the (delayed) input.  The detectors keep running so
  // dynamics pick up where they are on release; the band chain is skipped.
  if (bypass_state_ && bypass_mix_.settled()) {
    idle_bypass_ = true;
    for (int i = 0; i < num_samples; ++i) {
      const Frame x = {in[0][i], in[1][i]};
      const Frame sc =
          sidechain ? Frame{sidechain[0][i], sidechain[1][i]} : Frame{0.0, 0.0};
      Frame dry = x;
      if (mono) dry[0] = dry[1] = 0.5 * (x[0] + x[1]);
      ProcessDetectors(dry, sc);
      for (int ch = 0; ch < kNumChannels; ++ch)
        out[ch][i] = static_cast<float>(delay_[ch].Process(x[ch], latency_));
    }
    return;
  }
  // Leaving bypass: the band chain's state is stale, so restart it.  The
  // bypass crossfade (already started) hides the filters warming up.
  if (idle_bypass_) {
    idle_bypass_ = false;
    ResetBands();
  }

  int listen_group = -1;
  for (int g = 0; g < kNumGroups && listen_group < 0; ++g)
    if (params_.groups[g].sc_listen) listen_group = g;

  for (int i = 0; i < num_samples; ++i) {
    if (control_phase_ == 0) ControlUpdate(false);
    if (++control_phase_ == kControlBlock) control_phase_ = 0;

    const Frame x = {in[0][i], in[1][i]};
    const Frame sc =
        sidechain ? Frame{sidechain[0][i], sidechain[1][i]} : Frame{0.0, 0.0};
    Frame dry = x;
    if (mono) dry[0] = dry[1] = 0.5 * (x[0] + x[1]);

    ProcessDetectors(dry, sc);

    // Audio path is delayed by the lookahead.
    const Frame xd = {delay_[0].Process(x[0], latency_),
                      delay_[1].Process(x[1], latency_)};
    Frame chain_in = xd;
    if (mono) chain_in[0] = chain_in[1] = 0.5 * (xd[0] + xd[1]);

    Frame split, rest, solo;
    bool any_solo = false;
    ProcessChain(chain_in, split, rest, solo, any_solo);
    if (any_solo) split = rest = solo;

    Frame y = Encode(split, rest);
    if (gp.delta) {
      const Frame dry_enc = Encode({0.0, 0.0}, chain_in);
      y = {y[0] - dry_enc[0], y[1] - dry_enc[1]};
    }
    const double gain = output_gain_.Next();
    y = {y[0] * gain, y[1] * gain};
    if (listen_group >= 0)
      y = {groups_[listen_group].filtered(0),
           groups_[listen_group].filtered(1)};

    const double b = bypass_mix_.Next();
    out[0][i] = static_cast<float>((1.0 - b) * y[0] + b * xd[0]);
    out[1][i] = static_cast<float>((1.0 - b) * y[1] + b * xd[1]);
  }
}

}  // namespace eeq
