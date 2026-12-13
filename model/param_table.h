#ifndef ALLSTOPSEQ_MODEL_PARAM_TABLE_H_
#define ALLSTOPSEQ_MODEL_PARAM_TABLE_H_

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dsp/engine/params.h"

namespace eeq {

// The fixed, versioned host parameter list (ABOUT.md section 3.E).  Parameter
// IDs are positions in this list and must never change once released; new
// parameters are appended.  Each band and group occupies a contiguous block.

// Field order is the host order: most-used first.  The X/Y/Z slots are named
// "Freq", "Gain" and "Q" for hosts (their meaning for other band types is in
// ABOUT.md section 3.E).
enum class BandField {
  kBypass,
  kType,
  kX,
  kY,
  kZ,
  kDynOn,
  kDynGroup,
  kDynTarget,
  kDynRange,
  kDynMakeup,
  kDynBOn,
  kDynBGroup,
  kDynBTarget,
  kDynBRange,
  kOption,
  kChan,
  kSolo,
};
inline constexpr int kNumBandFields = 17;

enum class GroupField {
  kAttack,
  kHold,
  kRelease,
  kThreshold,
  kRise,
  kKnee,
  kMode,
  kAlpha,
  kRmsWindow,
  kInput,
  kDetect,
  kScFilter,
  kScHz,
  kLink,
  kScListen,
  kHysteresis,
  kRatio,  // Also the Span (SpanForRatio): one control for both, D22.
};
inline constexpr int kNumGroupFields = 17;

enum class GlobalField {
  kOutputMode,
  kGlobalScale,
  kDelta,
  kBypass,
  kOutputGain,
  kLookahead,
};
inline constexpr int kNumGlobalFields = 6;

inline constexpr int kFirstGroupParam = kNumBands * kNumBandFields;
inline constexpr int kFirstGlobalParam =
    kFirstGroupParam + kNumGroups * kNumGroupFields;
inline constexpr int kNumParams = kFirstGlobalParam + kNumGlobalFields;

constexpr int BandParamId(int band, BandField field) {
  return band * kNumBandFields + static_cast<int>(field);
}
constexpr int GroupParamId(int group, GroupField field) {
  return kFirstGroupParam + group * kNumGroupFields + static_cast<int>(field);
}
constexpr int GlobalParamId(GlobalField field) {
  return kFirstGlobalParam + static_cast<int>(field);
}

// A band's default Dyn Group: bands 1-2 use Group 1, 3-4 Group 2, and so on.
constexpr int DefaultDynGroup(int band) {
  return band * kNumGroups / kNumBands;
}

enum class ParamKind {
  kContinuous,  // Plain value in [min, max].
  kEnum,        // Integer index into enum_labels.
  kBool,
  kSlot,    // Normalized [0, 1]; meaning depends on the band type.
  kOption,  // Integer 0..kNumOptions-1; labels depend on the band type.
};

struct ParamSpec {
  std::string key;    // Stable state key, e.g. "band3.x".
  std::string name;   // Host name, e.g. "B3 X".
  std::string group;  // Host group, e.g. "Band 3".
  ParamKind kind = ParamKind::kContinuous;
  double min = 0.0;
  double max = 1.0;
  double default_value = 0.0;
  double step = 0.0;  // 0 = continuous.
  bool log = false;   // Logarithmic skew (continuous only).
  std::string unit;
  std::vector<std::string> enum_labels;
  bool automatable = true;
};

// All parameters, indexed by parameter ID (size kNumParams).
const std::vector<ParamSpec>& ParamTable();

// Host-side parameter values: plain values for continuous, enum and bool
// parameters, normalized values for slots.
using ParamValues = std::array<double, kNumParams>;

ParamValues DefaultParamValues();

// Clamps (and rounds enums/bools) into each parameter's legal range.
double SanitizeParamValue(int id, double value);

// Host values -> engine parameters.  `mono_output` applies the mono -> mono
// rules (D10): Split L/R sums its two sides and per-band Chan is ignored.
EngineParams BuildEngineParams(const ParamValues& values, bool mono_output);

// Engine parameters -> host values (used to load presets).  Slots a band type
// doesn't use get their defaults.
ParamValues ValuesFromEngineParams(const EngineParams& params);

// The edits (parameter ID, normalized value) that connect band's Dyn
// assignment `slot` (0 = A, 1 = B) to `group`: Target Gain with Range 0, to
// set on the graph or the card, or for a Vocoder, Shape at Amount -50%
// (Level mode, ducking) or 100% (Shape mode).
std::array<std::pair<int, double>, 4> ConnectEdits(const ParamValues& values,
                                                   int band, int slot,
                                                   int group);

// The detent nearest a parameter value (host units), for edits made in the
// plugin UI: levels (dB, phon) in 0.5 dB steps, times in 0.1 ms steps below
// 10 ms and 1 ms steps above, and other continuous parameters in their
// ParamSpec step.  Slots snap in their physical unit for the current band
// type.  Values without detents are returned unchanged.
double SnapParamValue(const ParamValues& values, int id, double value);

// For levels (dB, phon), the number of 0.5 dB detents across the range (so
// UI controls can move one detent at a time); 0 for other parameters.
int LevelDetentCount(const ParamValues& values, int id);

// Display text for a parameter value, using the current band type for slots.
std::string FormatParamValue(const ParamValues& values, int id, double value);

// A group's Ratio: its unit, and its text ("4.0:1"; "inf:1" at
// kRatioInfinity, shown as the infinity sign).
inline constexpr const char* kRatioUnit = ":1";
std::string FormatRatio(double ratio);
std::optional<double> ParseRatio(const std::string& text);

// What a group's Ratio control means for its assignments (D22): Gain
// targets use the ratio, Freq/Morph/Shape targets sweep across the Span it
// gives (SpanForRatio).  A Spectrum group's Freq and Shape targets use
// neither, nor does any assignment of a Vowel or Pitch group.
struct RatioUse {
  bool ratio = false;
  bool span = false;
  // The control shows (and edits) the Span: only Span targets use it.
  bool shows_span() const { return span && !ratio; }
};
RatioUse GroupRatioUse(const ParamValues& values, int group);
// The group a parameter ID belongs to (for a group parameter).
constexpr int RatioGroup(int id) {
  return (id - kFirstGroupParam) / kNumGroupFields;
}
// A Span's text: "20.0 dB" (decimals), the infinity sign for no sweep.
std::string FormatSpan(double span_db, int decimals);

// Inverse of FormatParamValue for slot, option and ratio parameters: returns the
// host value, or nullopt if the text can't be parsed (or the slot is unused).
std::optional<double> ParseSlotText(const ParamValues& values, int id,
                                    const std::string& text);

}  // namespace eeq

#endif  // ALLSTOPSEQ_MODEL_PARAM_TABLE_H_
