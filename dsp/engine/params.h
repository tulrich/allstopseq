#ifndef ALLSTOPSEQ_DSP_ENGINE_PARAMS_H_
#define ALLSTOPSEQ_DSP_ENGINE_PARAMS_H_

#include <array>
#include <limits>

namespace eeq {

inline constexpr int kNumBands = 8;
inline constexpr int kNumGroups = 4;
inline constexpr int kNumChannels = 2;
inline constexpr int kControlBlock = 16;  // samples per control sub-block
inline constexpr double kMaxLookaheadMs = 10.0;

// A band's filter type.  Every band always has one of the types before
// kOff; kOff (no filter) is internal: what a bypassed band fades to, and a
// band a preset file leaves out.  The Type parameter's index is the enum
// value, so kOff stays last.
enum class BandType {
  kPeak,
  kLowShelf,
  kHighShelf,
  kBandShelf,
  kLp,
  kHp,
  kNotch,
  kBp,
  kTilt,
  kFletcherMunson,
  kVowel,
  kVintageLow,
  kVintageHigh,
  kComb,
  kVocoder,
  kGain,
  kMatch,
  kOff,
};
inline constexpr int kNumBandTypes = static_cast<int>(BandType::kOff);

// What a Dyn assignment modulates.  Shape is a Vocoder's: its Dyn Range is
// the Amount of a Spectrum group's envelope (other types ignore it).
enum class DynTarget { kGain, kFreq, kMorph, kShape };
enum class Chan { kStereo, kLeft, kRight, kMid, kSide };
// The per-band Option, by band type.
enum class VowelWeighting { kNatural, kFlat };
// LP, HP.  24 is Linkwitz-Riley (a crossover); the others are Butterworth.
enum class FilterSlope { k6, k12, k18, k24, k36, k48 };
// Peak: Proportional narrows the bell as its gain grows
// (dsp/bands/band_design.h).
enum class PeakQ { kConstant, kProportional };
enum class VintageAtten { k5k, k10k, k20k };  // Vintage High
// Which harmonics of f0 a Comb's teeth sit on.
enum class CombHarmonics { kAll, kOdd, kEven };
// How a Vocoder follows its source (dsp/bands/vocoder.h).
// Vocoder: Level (the default) moves each region by how far the source
// is over the threshold there, so a negative Amount only cuts; Shape
// imposes the source's spectral shape (a talk box), boosting as well.
enum class VocoderMode { kLevel, kShape };
inline constexpr int kNumOptions = 6;

enum class DetectorInput { kInternalDry, kInternalBandSum, kExternalSc };
enum class ScFilter { kOff, kBp, kLp, kHp, kTilt, kKWeight };
enum class TriggerMode { kAbove, kBelow };
// What a group's D follows: input level (the gain computer), or the tracked
// vowel or pitch of the detector input (dsp/dynamics/tracker.h).  Spectrum
// also analyzes the input's spectral envelope
// (dsp/dynamics/spectral_envelope.h): Vocoder bands take on its shape, and
// every other band's D runs the gain computer on the level at the band's
// own frequency (Dyn Target Freq: follows the loudest point within Dyn
// Range of it).
// Level: the detector's level against the Threshold (dBFS).  Transient:
// how far the fast level jumps above the RMS Window average, against the
// Rise (dB), the same for soft and hard hits.  Vowel, Pitch: tracking.
// Spectrum: the spectral envelope, its level per band against the Threshold.
enum class DetectMode { kLevel, kTransient, kVowel, kPitch, kSpectrum };
inline constexpr double kRatioInfinity = 100.0;

// Freq, Morph and Shape targets sweep across a Span, derived from the
// group's Ratio (one control serves both, D22): the dB past the threshold
// at which they reach their full Dyn Range.  Span = kSpanPerRatio /
// (Ratio - 1): 4:1 is 20 dB, 11:1 is 6 dB, 2:1 is 60 dB; infinity is 0 (the
// full range at once) and 1:1 is infinite (no sweep).
inline constexpr double kSpanPerRatio = 60.0;
inline double SpanForRatio(double ratio) {
  if (ratio >= kRatioInfinity) return 0.0;
  if (ratio <= 1.0) return std::numeric_limits<double>::infinity();
  return kSpanPerRatio / (ratio - 1.0);
}
inline double RatioForSpan(double span_db) {
  if (!(span_db > kSpanPerRatio / (kRatioInfinity - 1.0))) {
    return kRatioInfinity;
  }
  return 1.0 + kSpanPerRatio / span_db;
}
// Whether the group's threshold, knee and so on apply.
inline bool UsesGainComputer(DetectMode m) {
  return m == DetectMode::kLevel || m == DetectMode::kTransient ||
         m == DetectMode::kSpectrum;
}
// Output modes (ABOUT.md section 3.D).  In the split modes, bands
// 1..kSplitBands pick the split side and the rest shape the residual.
enum class OutputMode { kNormal, kSplitLr, kSplit, kResidual };
inline constexpr int kSplitBands = 4;

// Physical (unnormalized) band parameters.  Meaning of x/y/z by type:
//   Peak, Low/HighShelf: x = Hz, y = gain dB, z = Q
//   BandShelf:           x = center Hz (geometric mean of the edges),
//                        y = plateau gain dB, z = width in octaves
//   LP, HP, Notch:       x = Hz, z = Q (y unused); LP and HP at 24 dB/oct
//                        are Linkwitz-Riley crossovers (LR4 at Q 0.707)
//   BP:                  x = Hz, y = gain dB (<= kBpOffDb is silence), z = Q
//   Gain:                y = broadband gain dB (<= kBpOffDb is silence)
//   Tilt:                x = pivot Hz, y = high-minus-low gain dB,
//                        z = width in octaves (the span of the ramp)
//   FletcherMunson:      y = phon delta (positive = boost lows/highs)
//   Vowel:               x = morph index 0..4, y = formant gain dB,
//                        z = tract scale
//   VintageLow:           x = Hz, y = boost dB, z = attenuation dB
//   VintageHigh:          x = boost Hz, y = boost dB, z = attenuation dB
//                        (a shelf at the Option's VintageAtten frequency)
//   Comb:                x = f0 Hz, y = tooth gain dB, z = tooth Q; teeth on
//                        the Option's CombHarmonics of f0
//   Vocoder:             x = formant shift (ratio), y = gain dB, z = range
//                        dB; Dyn Target Shape assignments from Spectrum
//                        groups set its shape, per the Option's VocoderMode
//   Match:               x = shift (ratio), y = amount % of its MatchCurve,
//                        z = max boost dB; Dyn Target Shape moves the
//                        amount (%) and Gain its output level
struct BandParams {
  BandType type = BandType::kOff;
  double x = 1000.0;
  double y = 0.0;
  double z = 0.70710678118654752440;
  int option = 0;  // Peak: PeakQ; Vowel: VowelWeighting; LP, HP:
                   // FilterSlope; Vintage High: VintageAtten; Comb:
                   // CombHarmonics; Vocoder: VocoderMode
  // -1 = none, else 0..kNumGroups-1 (see SubscribesTo).  A band can follow
  // a group with dyn_range 0, e.g. a preset set up for the user to turn up.
  int dyn_group = -1;
  DynTarget dyn_target = DynTarget::kGain;
  double dyn_range = 0.0;  // dB, octaves, morph index or Shape % (per
                           // dyn_target)
  // 0..1: broadband gain opposing the band's dynamic gain (Dyn Target Gain
  // on HasDynMakeup types), so e.g. ducking a band boosts everything else.
  double dyn_makeup = 0.0;
  // A second dynamics assignment ("Dyn B"), applied on top of the first,
  // e.g. a vowel-tracking group on Morph plus a level group on Gain.
  int dyn_b_group = -1;
  DynTarget dyn_b_target = DynTarget::kGain;
  double dyn_b_range = 0.0;
  Chan chan = Chan::kStereo;
  bool bypass = false;
  bool solo = false;
};

struct GroupParams {
  DetectMode detect = DetectMode::kLevel;
  DetectorInput input = DetectorInput::kInternalDry;
  ScFilter sc_filter = ScFilter::kOff;
  double sc_hz = 1000.0;
  bool sc_listen = false;
  double rms_window_ms = 15.0;
  double link = 1.0;            // 0..1
  double threshold_db = -20.0;  // dBFS, the trigger (but in Transient)
  double rise_db = 6.0;         // dB above the average, in Transient
  // Gain-target bands: the ratio of the change (compressor or expander,
  // section 3.B), with Dyn Range as the most it applies.  At or above
  // kRatioInfinity it is infinite (a limiter or gate).  Other targets
  // sweep across SpanForRatio(ratio).
  double ratio = 4.0;
  // Soft knee: the width (dB) of the curve's bend around the threshold.
  double knee_db = 6.0;
  // Once triggered, how far (dB) the trigger must fall back past the
  // threshold to release (a gate's open/close gap).
  double hysteresis_db = 0.0;
  TriggerMode mode = TriggerMode::kAbove;
  double attack_ms = 5.0;
  double hold_ms = 0.0;
  double release_ms = 100.0;
};

struct GlobalParams {
  OutputMode output_mode = OutputMode::kNormal;
  // Split L/R into a mono output: play the split side plus the residual (on
  // both channels) instead of one per channel.
  bool sum_split = false;
  double global_scale = 1.0;
  bool delta = false;
  bool bypass = false;
  double output_gain_db = 0.0;
  double lookahead_ms = 0.0;
};

// A Match band's loaded frequency response (dsp/bands/match.h): the
// target in dB at kMatchBands points 1/6 octave apart from kMatchLoHz, and
// the bell gains that reproduce it at 100%.  Kept with the band, whatever
// its type.
inline constexpr int kMatchBands = 61;
inline constexpr double kMatchLoHz = 20.0;
inline constexpr double kMatchSpacingOct = 1.0 / 6.0;
using MatchShape = std::array<float, kMatchBands>;
struct MatchCurve {
  std::array<char, 64> name{};  // Empty: none loaded.
  MatchShape db{};
  MatchShape gains{};
  // db is the loaded or learned curve flipped (a measurement's correction).
  bool inverted = false;

  bool loaded() const { return name[0] != '\0'; }
  // The fit follows from the target.
  bool operator==(const MatchCurve& o) const {
    return name == o.name && db == o.db && inverted == o.inverted;
  }
};
using MatchCurves = std::array<MatchCurve, kNumBands>;

struct EngineParams {
  std::array<BandParams, kNumBands> bands{};
  std::array<GroupParams, kNumGroups> groups{};
  GlobalParams global{};
  MatchCurves match{};
};

inline constexpr double kBpOffDb = -60.0;
// A Notch's depth at its center while a Gain assignment fills it in; a
// Gain change of +kNotchDepthDb fills it flat.  (Static, it's a true
// notch.)
inline constexpr double kNotchDepthDb = 60.0;

// Whether either of a band's dynamics assignments uses group g.
inline bool SubscribesTo(const BandParams& bp, int g) {
  return bp.dyn_group == g || bp.dyn_b_group == g;
}

// Bands whose dynamic gain can be offset by Dyn Makeup.
inline bool HasDynMakeup(BandType t) {
  return t == BandType::kPeak || t == BandType::kLowShelf ||
         t == BandType::kHighShelf || t == BandType::kBandShelf ||
         t == BandType::kVowel || t == BandType::kVintageLow ||
         t == BandType::kVintageHigh;
}

// LP and HP at 24 dB/oct (Linkwitz-Riley).  When one is the only band on
// the split side, the residual is its complementary crossover band.
inline bool IsCrossover(BandType t, int option) {
  return (t == BandType::kLp || t == BandType::kHp) &&
         option == static_cast<int>(FilterSlope::k24);
}

// The split side (bands 1..kSplitBands) in the split output modes.
struct SplitSide {
  int bands = 0;       // Bands that are on and not bypassed.  With none,
                       // nothing is split off.
  int crossover = -1;  // The only band, when it's a crossover; else -1.
};
inline SplitSide SplitSideOf(const EngineParams& p) {
  SplitSide s;
  int last = -1;
  for (int b = 0; b < kSplitBands; ++b) {
    const BandParams& bp = p.bands[b];
    if (bp.type != BandType::kOff && !bp.bypass) ++s.bands, last = b;
  }
  if (s.bands == 1 && IsCrossover(p.bands[last].type, p.bands[last].option)) {
    s.crossover = last;
  }
  return s;
}

}  // namespace eeq

#endif  // ALLSTOPSEQ_DSP_ENGINE_PARAMS_H_
