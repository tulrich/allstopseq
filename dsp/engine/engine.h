#ifndef EVERYTHINGEQ_DSP_ENGINE_ENGINE_H_
#define EVERYTHINGEQ_DSP_ENGINE_ENGINE_H_

#include <array>

#include "dsp/bands/band_processor.h"
#include "dsp/bands/match.h"
#include "dsp/bands/vocoder.h"
#include "dsp/dynamics/dynamics_group.h"
#include "dsp/engine/delay_line.h"
#include "dsp/engine/params.h"

namespace eeq {

// The complete Everything EQ signal path for one plugin instance.
//
// Thread model: Prepare(), SetParams() and Process() are called from the
// audio thread (or with the audio thread stopped).  Process() does not
// allocate, lock or block.
class Engine {
 public:
  // Crossfade time for global bypass and FadeInFromDry().
  static constexpr double kBypassFadeMs = 4.0;

  // Allocates.  Must be called before Process() and on sample-rate change.
  void Prepare(double sample_rate);
  void Reset();
  // Starts from the (delayed) dry signal and crossfades to the current
  // output, e.g. after a host reset, so filters warming up from silence
  // don't click.
  void FadeInFromDry();

  // Takes effect at the next control sub-block.
  void SetParams(const EngineParams& p);
  const EngineParams& params() const { return params_; }

  // Stereo in/out.  sidechain may be null (treated as silence).
  // in and out may alias.
  void Process(const float* const* in, const float* const* sidechain,
               float* const* out, int num_samples);

  // Whether groups no band uses keep running (for their displays, while the
  // editor is open).  Otherwise they idle, reset, until a band subscribes.
  void set_run_idle_groups(bool run) { run_idle_groups_ = run; }

  // Reported plugin latency (lookahead), in samples.
  int latency_samples() const { return latency_; }

  double sample_rate() const { return fs_; }
  const DynamicsGroup& group(int g) const { return groups_[g]; }
  DynamicsGroup& mutable_group(int g) { return groups_[g]; }
  const BandSlot& band(int b) const { return slots_[b]; }
  // A Vocoder band's current shape (flat for other types).
  const VocoderShape& vocoder_shape(int b) const { return vocoder_shapes_[b]; }
  // The control values last applied to band b's Dyn A (slot 0) and Dyn B
  // (slot 1): the fraction of its Dyn Range the assignment applies (the
  // group's D, or the band's own reading for a Gain target or a Spectrum
  // group; in [-1, 1] for a Spectrum group's Dyn Target Freq).  Of the two
  // channels, the larger.
  double band_control(int b, int slot) const { return band_controls_[b][slot]; }
  // The largest band control (in magnitude) following group g since the
  // last call, or -1 if no band follows it.
  double TakeGroupActivity(int g) {
    const double a = group_activity_[g];
    group_activity_[g] = -1.0;
    return a;
  }

 private:
  using Frame = std::array<double, kNumChannels>;

  int BypassFadeSamples() const;
  // Clears the band chain's filter state and snaps its designs to the
  // current detector state.
  void ResetBands();
  // Runs every group's detector on one frame of undelayed input.
  void ProcessDetectors(const Frame& dry, const Frame& sc);
  // Decides which groups run this block (see set_run_idle_groups).
  void UpdateGroupActivity();
  void ControlUpdate(bool snap_now);
  void ApplyStaticDesigns(bool snap_now);
  // Runs the band chain.  In the split modes, `split` gets what bands
  // 1..kSplitBands pick and `rest` the residual after the other bands; in
  // Normal, `split` is silent and `rest` is the whole chain.
  void ProcessChain(const Frame& chain_in, Frame& split, Frame& rest,
                    Frame& solo, bool& any_solo);
  Frame Encode(const Frame& split, const Frame& rest) const;

  double fs_ = 48000.0;
  bool prepared_ = false;
  EngineParams params_{};
  bool params_dirty_ = true;
  int latency_ = 0;
  int control_phase_ = 0;

  // Each band's routing in the chain, from params_ (ApplyStaticDesigns).
  struct ChainBand {
    bool on = false;    // Not Off or bypassed (it may still be fading).
    bool ms = false;    // Works on mid/side.
    bool both = true;   // Touches both components.
    bool first = true;  // Else only the second (R or side).
    bool solo = false;
    bool still = true;  // No group moves it.
  };
  // Control updates each still band has had since its settings changed
  // (not counting those during a crossfade); after a few it has settled
  // (and gone idle if flat), and ControlUpdate skips it.
  std::array<int, kNumBands> still_updates_{};
  bool any_group_active_ = false;
  std::array<ChainBand, kNumBands> chain_{};

  std::array<BandSlot, kNumBands> slots_{};
  std::array<DetectorFilter, kNumBands> band_detectors_{};
  std::array<DetectorFilter, kNumBands> solo_filters_{};
  std::array<DynamicsGroup, kNumGroups> groups_{};
  std::array<bool, kNumGroups> group_active_{};
  bool run_idle_groups_ = true;
  // Each band's own smoothing per assignment (Dyn A, Dyn B) and channel,
  // for Gain targets and Spectrum readings; the controls last applied; each
  // group's activity; and a Vocoder's shape.
  std::array<std::array<std::array<DynamicsGroup::Follower, kNumChannels>, 2>,
             kNumBands>
      followers_{};
  std::array<double, kNumGroups> group_activity_{-1.0, -1.0, -1.0, -1.0};
  std::array<std::array<double, 2>, kNumBands> band_controls_{};
  std::array<VocoderShape, kNumBands> vocoder_shapes_{};
  std::array<VocoderDesigner, kNumBands> vocoder_designers_{};
  std::array<MatchDesigner, kNumBands> match_designers_{};
  std::array<DelayLine, kNumChannels> delay_{};

  // 1 while any band on the split side is on (else nothing is split off),
  // ramped so that toggling one crossfades.
  LinearRamp split_gain_;
  // The split side's only band, when it's a crossover; else -1.
  int split_xover_band_ = -1;
  LinearRamp bypass_mix_;
  LinearRamp output_gain_;
  bool bypass_state_ = false;
  // Fully bypassed: only the detectors and the delay line run; the band
  // chain restarts from reset state when bypass is released.
  bool idle_bypass_ = false;
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_DSP_ENGINE_ENGINE_H_
