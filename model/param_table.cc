#include "model/param_table.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

#include "dsp/dynamics/tracker.h"
#include "model/assignment_check.h"
#include "model/slot_mapping.h"

namespace eeq {
namespace {

// UI detents (SnapParamValue).
constexpr double kLevelDetentDb = 0.25;
// Ratios snap to 0.1 below this and to whole numbers above.
constexpr double kFineRatioLimit = 10.0;
constexpr double kRatioDetent = 0.1;
// Times ("ms") snap to their step below this and to 1 ms above.
constexpr double kFineTimeLimitMs = 10.0;

double SnapTo(double value, double detent) {
  return std::round(value / detent) * detent;
}

ParamSpec Continuous(std::string key, std::string name, std::string group,
                     double min, double max, double def, std::string unit,
                     bool log = false, double step = 0.0) {
  ParamSpec s;
  s.key = std::move(key);
  s.name = std::move(name);
  s.group = std::move(group);
  s.kind = ParamKind::kContinuous;
  s.min = min;
  s.max = max;
  s.default_value = def;
  s.unit = std::move(unit);
  s.log = log;
  s.step = step;
  return s;
}

ParamSpec Enum(std::string key, std::string name, std::string group, int def,
               std::vector<std::string> labels) {
  ParamSpec s;
  s.key = std::move(key);
  s.name = std::move(name);
  s.group = std::move(group);
  s.kind = ParamKind::kEnum;
  s.min = 0.0;
  s.max = static_cast<double>(labels.size() - 1);
  s.default_value = def;
  s.step = 1.0;
  s.enum_labels = std::move(labels);
  return s;
}

ParamSpec Bool(std::string key, std::string name, std::string group, bool def) {
  ParamSpec s = Enum(std::move(key), std::move(name), std::move(group),
                     def ? 1 : 0, {"Off", "On"});
  s.kind = ParamKind::kBool;
  return s;
}

// The per-band Option: its labels depend on the band type (OptionLabels).
ParamSpec OptionParam(std::string key, std::string name, std::string group,
                      int def) {
  ParamSpec s;
  s.key = std::move(key);
  s.name = std::move(name);
  s.group = std::move(group);
  s.kind = ParamKind::kOption;
  s.min = 0.0;
  s.max = kNumOptions - 1;
  s.default_value = def;
  s.step = 1.0;
  return s;
}

ParamSpec SlotParam(std::string key, std::string name, std::string group) {
  ParamSpec s;
  s.key = std::move(key);
  s.name = std::move(name);
  s.group = std::move(group);
  s.kind = ParamKind::kSlot;
  s.min = 0.0;
  s.max = 1.0;
  s.default_value = kSlotDefault;
  return s;
}

// 12 dB/oct for LP and HP, Proportional Q for Peak; the first choice
// otherwise.
int DefaultOption(BandType type) {
  if (type == BandType::kLp || type == BandType::kHp) {
    return static_cast<int>(FilterSlope::k12);
  }
  if (type == BandType::kPeak) return static_cast<int>(PeakQ::kProportional);
  return 0;
}

// The default band layout: a conventional 8-band EQ.  The HP and LP bands
// start bypassed so that a fresh instance is transparent.
struct DefaultBand {
  BandType type;
  double hz;
  bool bypass;
};
constexpr DefaultBand kDefaultBands[kNumBands] = {
    {BandType::kHp, 30.0, true},           {BandType::kLowShelf, 100.0, false},
    {BandType::kPeak, 150.0, false},       {BandType::kPeak, 500.0, false},
    {BandType::kBandShelf, 1000.0, false}, {BandType::kPeak, 2000.0, false},
    {BandType::kHighShelf, 4000.0, false}, {BandType::kLp, 8000.0, true},
};

std::vector<ParamSpec> MakeTable() {
  // Each spec is placed by its field, so the host order is defined only by
  // the BandField / GroupField / GlobalField enums.
  std::vector<ParamSpec> t(kNumParams);
  for (int b = 0; b < kNumBands; ++b) {
    const std::string k = "band" + std::to_string(b + 1) + ".";
    const std::string n = "B" + std::to_string(b + 1) + " ";
    const std::string g = "Band " + std::to_string(b + 1);
    auto at = [&](BandField f) -> ParamSpec& { return t[BandParamId(b, f)]; };
    const DefaultBand& d = kDefaultBands[b];
    at(BandField::kBypass) = Bool(k + "bypass", n + "Bypass", g, d.bypass);
    at(BandField::kType) =
        Enum(k + "type", n + "Type", g, static_cast<int>(d.type),
             {"Peak", "Low Shelf", "High Shelf", "Band Shelf", "LP", "HP",
              "Notch", "BP", "Tilt", "Fletcher-Munson", "Vowel", "Vintage Low",
              "Vintage High", "Comb", "Vocoder", "Gain", "Match"});
    at(BandField::kX) = SlotParam(k + "x", n + "Freq", g);
    at(BandField::kX).default_value =
        SlotFromPhysical(*SlotMappingFor(d.type, Slot::kX), d.hz);
    at(BandField::kY) = SlotParam(k + "y", n + "Gain", g);
    at(BandField::kZ) = SlotParam(k + "z", n + "Q", g);
    at(BandField::kDynOn) = Bool(k + "dyn_on", n + "Dyn On", g, false);
    at(BandField::kDynGroup) =
        Enum(k + "dyn_group", n + "Dyn Group", g, DefaultDynGroup(b),
             {"Group 1", "Group 2", "Group 3", "Group 4"});
    at(BandField::kDynTarget) = Enum(k + "dyn_target", n + "Dyn Target", g, 0,
                                     {"Gain", "Freq", "Morph", "Shape"});
    at(BandField::kDynRange) = SlotParam(k + "dyn_range", n + "Dyn Range", g);
    at(BandField::kDynMakeup) = Continuous(k + "dyn_makeup", n + "Dyn Makeup",
                                           g, 0.0, 100.0, 0.0, "%", false, 0.1);
    at(BandField::kDynBOn) = Bool(k + "dyn_b_on", n + "Dyn B On", g, false);
    at(BandField::kDynBGroup) =
        Enum(k + "dyn_b_group", n + "Dyn B Group", g, DefaultDynGroup(b),
             {"Group 1", "Group 2", "Group 3", "Group 4"});
    at(BandField::kDynBTarget) = Enum(k + "dyn_b_target", n + "Dyn B Target", g,
                                      0, {"Gain", "Freq", "Morph", "Shape"});
    at(BandField::kDynBRange) =
        SlotParam(k + "dyn_b_range", n + "Dyn B Range", g);
    at(BandField::kOption) =
        OptionParam(k + "option", n + "Option", g, DefaultOption(d.type));
    at(BandField::kChan) =
        Enum(k + "chan", n + "Chan", g, 0, {"Stereo", "L", "R", "Mid", "Side"});
    at(BandField::kSolo) = Bool(k + "solo", n + "Solo", g, false);
    // Routing choices aren't offered for automation.
    for (BandField f :
         {BandField::kType, BandField::kDynOn, BandField::kDynGroup,
          BandField::kDynTarget, BandField::kDynBOn, BandField::kDynBGroup,
          BandField::kDynBTarget, BandField::kOption, BandField::kChan,
          BandField::kSolo}) {
      at(f).automatable = false;
    }
  }
  for (int i = 0; i < kNumGroups; ++i) {
    const std::string k = "group" + std::to_string(i + 1) + ".";
    const std::string n = "G" + std::to_string(i + 1) + " ";
    const std::string g = "Group " + std::to_string(i + 1);
    auto at = [&](GroupField f) -> ParamSpec& { return t[GroupParamId(i, f)]; };
    at(GroupField::kAttack) = Continuous(k + "attack_ms", n + "Attack", g, 0.1,
                                         500.0, 5.0, "ms", true, 0.1);
    at(GroupField::kHold) = Continuous(k + "hold_ms", n + "Hold", g, 0.0, 500.0,
                                       0.0, "ms", false, 0.1);
    at(GroupField::kRelease) = Continuous(k + "release_ms", n + "Release", g,
                                          1.0, 5000.0, 100.0, "ms", true, 1.0);
    at(GroupField::kThreshold) =
        Continuous(k + "threshold_db", n + "Threshold", g, -70.0, 0.0, -20.0,
                   "dB", false, kLevelDetentDb);
    at(GroupField::kRise) = Continuous(k + "rise_db", n + "Rise", g, 0.0, 30.0,
                                       6.0, "dB", false, kLevelDetentDb);
    at(GroupField::kKnee) = Continuous(k + "knee_db", n + "Knee", g, 0.0, 30.0,
                                       6.0, "dB", false, kLevelDetentDb);
    at(GroupField::kRatio) =
        Continuous(k + "ratio", n + "Ratio", g, 1.0, kRatioInfinity, 4.0,
                   kRatioUnit, true, kRatioDetent);
    at(GroupField::kHysteresis) =
        Continuous(k + "hysteresis_db", n + "Hysteresis", g, 0.0, 30.0, 0.0,
                   "dB", false, kLevelDetentDb);
    at(GroupField::kMode) =
        Enum(k + "mode", n + "Mode", g, 0, {"Above", "Below"});
    at(GroupField::kRmsWindow) =
        Continuous(k + "rms_window_ms", n + "RMS Window", g, 1.0, 400.0, 15.0,
                   "ms", true, 0.1);
    at(GroupField::kInput) =
        Enum(k + "input", n + "Input", g, 0,
             {"Internal Dry", "Internal Band-Sum", "External SC"});
    at(GroupField::kDetect) = Enum(k + "detect", n + "Detect", g, 0,
                                   {"Level", "Transient", "Vowel", "Pitch", "Spectrum"});
    at(GroupField::kScFilter) =
        Enum(k + "sc_filter", n + "SC Filter", g, 0,
             {"Off", "BP", "LP", "HP", "Tilt", "K-Weight"});
    at(GroupField::kScHz) = Continuous(k + "sc_hz", n + "SC Hz", g, 20.0,
                                       20000.0, 1000.0, "Hz", true, 1.0);
    at(GroupField::kLink) = Continuous(k + "link", n + "Link", g, 0.0, 100.0,
                                       100.0, "%", false, 1.0);
    at(GroupField::kScListen) =
        Bool(k + "sc_listen", n + "SC Listen", g, false);
    for (GroupField f :
         {GroupField::kMode, GroupField::kInput, GroupField::kScFilter,
          GroupField::kLink, GroupField::kScListen}) {
      at(f).automatable = false;
    }
  }
  const std::string g = "Global";
  auto at = [&](GlobalField f) -> ParamSpec& { return t[GlobalParamId(f)]; };
  at(GlobalField::kOutputMode) =
      Enum("global.output_mode", "Output Mode", g, 0,
           {"Normal", "Split L/R", "Split", "Residual"});
  at(GlobalField::kGlobalScale) = Continuous(
      "global.global_scale", "Scale", g, -100.0, 200.0, 100.0, "%", false, 1.0);
  at(GlobalField::kDelta) = Bool("global.delta", "Delta", g, false);
  at(GlobalField::kBypass) = Bool("global.bypass", "Bypass", g, false);
  at(GlobalField::kOutputGain) =
      Continuous("global.output_gain_db", "Output Gain", g, -12.0, 12.0, 0.0,
                 "dB", false, kLevelDetentDb);
  at(GlobalField::kLookahead) =
      Continuous("global.lookahead_ms", "Lookahead", g, 0.0, kMaxLookaheadMs,
                 0.0, "ms", false, 0.1);
  for (GlobalField f : {GlobalField::kOutputMode, GlobalField::kDelta,
                        GlobalField::kLookahead}) {
    at(f).automatable = false;
  }
  return t;
}

int Int(double v) { return static_cast<int>(std::lround(v)); }

BandType BandTypeOf(const ParamValues& v, int band) {
  return static_cast<BandType>(Int(v[BandParamId(band, BandField::kType)]));
}

double PhysicalSlot(BandType type, Slot slot, double normalized,
                    double fallback) {
  const std::optional<SlotMapping> m = SlotMappingFor(type, slot);
  return m ? SlotToPhysical(*m, normalized) : fallback;
}

double NormalizedSlot(BandType type, Slot slot, double physical) {
  const std::optional<SlotMapping> m = SlotMappingFor(type, slot);
  return m ? SlotFromPhysical(*m, physical) : kSlotDefault;
}

}  // namespace

const std::vector<ParamSpec>& ParamTable() {
  static const std::vector<ParamSpec> table = MakeTable();
  return table;
}

ParamValues DefaultParamValues() {
  ParamValues v{};
  const std::vector<ParamSpec>& t = ParamTable();
  for (int i = 0; i < kNumParams; ++i) v[i] = t[i].default_value;
  return v;
}

std::vector<std::pair<int, double>> ConnectEdits(const ParamValues& v,
                                                 int band, int slot,
                                                 int group) {
  const bool a = slot == 0;
  const BandType type = BandTypeOf(v, band);
  const ConnectDefaults d = DefaultConnection(
      type, Int(v[BandParamId(band, BandField::kOption)]),
      static_cast<DetectMode>(Int(v[GroupParamId(group, GroupField::kDetect)])));
  const int target_id =
      BandParamId(band, a ? BandField::kDynTarget : BandField::kDynBTarget);
  const double targets =
      static_cast<double>(ParamTable()[target_id].enum_labels.size() - 1);
  std::vector<std::pair<int, double>> edits = {
      {BandParamId(band, a ? BandField::kDynOn : BandField::kDynBOn), 1.0},
      {BandParamId(band, a ? BandField::kDynGroup : BandField::kDynBGroup),
       group / static_cast<double>(kNumGroups - 1)},
      {target_id, static_cast<int>(d.target) / targets},
      {BandParamId(band, a ? BandField::kDynRange : BandField::kDynBRange),
       SlotFromPhysical(DynRangeMapping(d.target), d.range)},
  };
  if (d.x) {
    if (const std::optional<SlotMapping> m = SlotMappingFor(type, Slot::kX)) {
      edits.push_back(
          {BandParamId(band, BandField::kX), SlotFromPhysical(*m, *d.x)});
    }
  }
  return edits;
}

double SanitizeParamValue(int id, double value) {
  const ParamSpec& s = ParamTable()[id];
  if (!std::isfinite(value)) return s.default_value;
  value = std::clamp(value, s.min, s.max);
  if (s.kind == ParamKind::kEnum || s.kind == ParamKind::kBool ||
      s.kind == ParamKind::kOption) {
    value = std::round(value);
  }
  return value;
}

EngineParams BuildEngineParams(const ParamValues& v, bool mono_output) {
  EngineParams p;
  const BandParams defaults{};
  for (int b = 0; b < kNumBands; ++b) {
    auto at = [&](BandField f) { return v[BandParamId(b, f)]; };
    BandParams& bp = p.bands[b];
    bp.type = BandTypeOf(v, b);
    bp.x = PhysicalSlot(bp.type, Slot::kX, at(BandField::kX), defaults.x);
    bp.y = PhysicalSlot(bp.type, Slot::kY, at(BandField::kY), defaults.y);
    bp.z = PhysicalSlot(bp.type, Slot::kZ, at(BandField::kZ), defaults.z);
    // Clamp to the type's choices (the parameter spans the longest list).
    bp.option = std::clamp(Int(at(BandField::kOption)), 0,
                           std::max(0, OptionCount(bp.type) - 1));
    bp.dyn_target = static_cast<DynTarget>(Int(at(BandField::kDynTarget)));
    bp.dyn_range = SlotToPhysical(DynRangeMapping(bp.dyn_target),
                                  at(BandField::kDynRange));
    bp.dyn_makeup = at(BandField::kDynMakeup) / 100.0;
    bp.dyn_b_target = static_cast<DynTarget>(Int(at(BandField::kDynBTarget)));
    bp.dyn_b_range = SlotToPhysical(DynRangeMapping(bp.dyn_b_target),
                                    at(BandField::kDynBRange));
    // An assignment that's off follows no group and has no range (D19).
    if (at(BandField::kDynOn) >= 0.5) {
      bp.dyn_group = Int(at(BandField::kDynGroup));
    } else {
      bp.dyn_range = 0.0;
    }
    if (at(BandField::kDynBOn) >= 0.5) {
      bp.dyn_b_group = Int(at(BandField::kDynBGroup));
    } else {
      bp.dyn_b_range = 0.0;
    }
    bp.chan = mono_output ? Chan::kStereo
                          : static_cast<Chan>(Int(at(BandField::kChan)));
    bp.bypass = at(BandField::kBypass) >= 0.5;
    bp.solo = at(BandField::kSolo) >= 0.5;
  }
  for (int i = 0; i < kNumGroups; ++i) {
    auto at = [&](GroupField f) { return v[GroupParamId(i, f)]; };
    GroupParams& gp = p.groups[i];
    gp.input = static_cast<DetectorInput>(Int(at(GroupField::kInput)));
    gp.detect = static_cast<DetectMode>(Int(at(GroupField::kDetect)));
    gp.sc_filter = static_cast<ScFilter>(Int(at(GroupField::kScFilter)));
    gp.sc_hz = at(GroupField::kScHz);
    gp.sc_listen = at(GroupField::kScListen) >= 0.5;
    gp.rms_window_ms = at(GroupField::kRmsWindow);
    gp.link = at(GroupField::kLink) / 100.0;
    gp.threshold_db = at(GroupField::kThreshold);
    gp.rise_db = at(GroupField::kRise);
    gp.ratio = at(GroupField::kRatio);
    gp.knee_db = at(GroupField::kKnee);
    gp.hysteresis_db = at(GroupField::kHysteresis);
    gp.mode = static_cast<TriggerMode>(Int(at(GroupField::kMode)));
    gp.attack_ms = at(GroupField::kAttack);
    gp.hold_ms = at(GroupField::kHold);
    gp.release_ms = at(GroupField::kRelease);
  }
  auto at = [&](GlobalField f) { return v[GlobalParamId(f)]; };
  GlobalParams& gl = p.global;
  // A mono output can't carry Split L/R; it plays both sides summed.
  gl.output_mode = static_cast<OutputMode>(Int(at(GlobalField::kOutputMode)));
  gl.sum_split = mono_output && gl.output_mode == OutputMode::kSplitLr;
  gl.global_scale = at(GlobalField::kGlobalScale) / 100.0;
  gl.delta = at(GlobalField::kDelta) >= 0.5;
  gl.bypass = at(GlobalField::kBypass) >= 0.5;
  gl.output_gain_db = at(GlobalField::kOutputGain);
  gl.lookahead_ms = at(GlobalField::kLookahead);
  return p;
}

ParamValues ValuesFromEngineParams(const EngineParams& p) {
  ParamValues v = DefaultParamValues();
  for (int b = 0; b < kNumBands; ++b) {
    auto set = [&](BandField f, double x) { v[BandParamId(b, f)] = x; };
    const BandParams& bp = p.bands[b];
    if (bp.type == BandType::kOff) {
      // A band the preset leaves out: the default layout's, bypassed.
      set(BandField::kBypass, 1.0);
      continue;
    }
    set(BandField::kType, static_cast<int>(bp.type));
    set(BandField::kX, NormalizedSlot(bp.type, Slot::kX, bp.x));
    set(BandField::kY, NormalizedSlot(bp.type, Slot::kY, bp.y));
    set(BandField::kZ, NormalizedSlot(bp.type, Slot::kZ, bp.z));
    set(BandField::kOption, bp.option);
    const bool dynamic = bp.dyn_group >= 0 && bp.dyn_group < kNumGroups;
    set(BandField::kDynOn, dynamic);
    set(BandField::kDynGroup, dynamic ? bp.dyn_group : DefaultDynGroup(b));
    set(BandField::kDynTarget, static_cast<int>(bp.dyn_target));
    set(BandField::kDynRange, SlotFromPhysical(DynRangeMapping(bp.dyn_target),
                                               dynamic ? bp.dyn_range : 0.0));
    set(BandField::kDynMakeup, bp.dyn_makeup * 100.0);
    const bool dynamic_b = bp.dyn_b_group >= 0 && bp.dyn_b_group < kNumGroups;
    set(BandField::kDynBOn, dynamic_b);
    set(BandField::kDynBGroup, dynamic_b ? bp.dyn_b_group : DefaultDynGroup(b));
    set(BandField::kDynBTarget, static_cast<int>(bp.dyn_b_target));
    set(BandField::kDynBRange,
        SlotFromPhysical(DynRangeMapping(bp.dyn_b_target),
                         dynamic_b ? bp.dyn_b_range : 0.0));
    set(BandField::kChan, static_cast<int>(bp.chan));
    set(BandField::kBypass, bp.bypass);
    set(BandField::kSolo, bp.solo);
  }
  for (int i = 0; i < kNumGroups; ++i) {
    auto set = [&](GroupField f, double x) { v[GroupParamId(i, f)] = x; };
    const GroupParams& gp = p.groups[i];
    set(GroupField::kInput, static_cast<int>(gp.input));
    set(GroupField::kDetect, static_cast<int>(gp.detect));
    set(GroupField::kScFilter, static_cast<int>(gp.sc_filter));
    set(GroupField::kScHz, gp.sc_hz);
    set(GroupField::kScListen, gp.sc_listen);
    set(GroupField::kRmsWindow, gp.rms_window_ms);
    set(GroupField::kLink, gp.link * 100.0);
    set(GroupField::kThreshold, gp.threshold_db);
    set(GroupField::kRise, gp.rise_db);
    set(GroupField::kRatio, gp.ratio);
    set(GroupField::kKnee, gp.knee_db);
    set(GroupField::kHysteresis, gp.hysteresis_db);
    set(GroupField::kMode, static_cast<int>(gp.mode));
    set(GroupField::kAttack, gp.attack_ms);
    set(GroupField::kHold, gp.hold_ms);
    set(GroupField::kRelease, gp.release_ms);
  }
  auto set = [&](GlobalField f, double x) { v[GlobalParamId(f)] = x; };
  const GlobalParams& gl = p.global;
  set(GlobalField::kOutputMode, static_cast<int>(gl.output_mode));
  set(GlobalField::kGlobalScale, gl.global_scale * 100.0);
  set(GlobalField::kDelta, gl.delta);
  set(GlobalField::kBypass, gl.bypass);
  set(GlobalField::kOutputGain, gl.output_gain_db);
  set(GlobalField::kLookahead, gl.lookahead_ms);
  for (int i = 0; i < kNumParams; ++i) v[i] = SanitizeParamValue(i, v[i]);
  return v;
}

namespace {

// The mapping behind a slot parameter of the current band, if any.
std::optional<SlotMapping> MappingForSlotParam(const ParamValues& values,
                                               int id) {
  if (id < 0 || id >= kFirstGroupParam) return std::nullopt;
  const int band = id / kNumBandFields;
  const auto field = static_cast<BandField>(id % kNumBandFields);
  switch (field) {
    case BandField::kDynRange:
      return DynRangeMapping(static_cast<DynTarget>(
          Int(values[BandParamId(band, BandField::kDynTarget)])));
    case BandField::kDynBRange:
      return DynRangeMapping(static_cast<DynTarget>(
          Int(values[BandParamId(band, BandField::kDynBTarget)])));
    case BandField::kX:
      return SlotMappingFor(BandTypeOf(values, band), Slot::kX);
    case BandField::kY:
      return SlotMappingFor(BandTypeOf(values, band), Slot::kY);
    case BandField::kZ:
      return SlotMappingFor(BandTypeOf(values, band), Slot::kZ);
    default:
      return std::nullopt;
  }
}

}  // namespace

double SnapParamValue(const ParamValues& values, int id, double value) {
  const ParamSpec& s = ParamTable()[id];
  if (s.kind == ParamKind::kContinuous) {
    if (s.step <= 0.0) return value;
    // A Ratio shown as a Span snaps in the Span's level steps.
    if (s.unit == kRatioUnit && GroupRatioUse(values, RatioGroup(id)).shows_span()) {
      const double span = SpanForRatio(value);
      if (!std::isfinite(span)) return s.min;
      return std::clamp(RatioForSpan(SnapTo(span, kLevelDetentDb)), s.min,
                        s.max);
    }
    double detent = s.step;
    if ((s.unit == "ms" && value >= kFineTimeLimitMs) ||
        (s.unit == kRatioUnit && value >= kFineRatioLimit)) {
      detent = std::max(detent, 1.0);
    }
    return std::clamp(SnapTo(value, detent), s.min, s.max);
  }
  if (s.kind != ParamKind::kSlot) return value;
  const std::optional<SlotMapping> m = MappingForSlotParam(values, id);
  if (!m) return value;
  const std::string unit = m->unit;
  if (unit != "dB" && unit != "phon") return value;
  return SlotFromPhysical(*m,
                          SnapTo(SlotToPhysical(*m, value), kLevelDetentDb));
}

int LevelDetentCount(const ParamValues& values, int id) {
  const ParamSpec& s = ParamTable()[id];
  double span = 0.0;
  if (s.kind == ParamKind::kContinuous && s.unit == "dB") {
    span = s.max - s.min;
  } else if (const std::optional<SlotMapping> m =
                 MappingForSlotParam(values, id)) {
    const std::string unit = m->unit;
    if (unit == "dB" || unit == "phon") span = m->max - m->min;
  }
  return static_cast<int>(std::lround(span / kLevelDetentDb));
}

namespace {
// Whether id is a band's X while the band tracks a Pitch group.
bool IsPitchTrackedX(const ParamValues& values, int id) {
  return id < kFirstGroupParam &&
         id % kNumBandFields == static_cast<int>(BandField::kX) &&
         TracksPitch(values, id / kNumBandFields);
}
}  // namespace

std::string FormatParamValue(const ParamValues& values, int id, double value) {
  const ParamSpec& s = ParamTable()[id];
  char buf[48];
  switch (s.kind) {
    case ParamKind::kEnum:
    case ParamKind::kBool:
      return s.enum_labels[std::clamp(Int(value), 0, static_cast<int>(s.max))];
    case ParamKind::kContinuous:
      if (s.unit == kRatioUnit) {
        const RatioUse use = GroupRatioUse(values, RatioGroup(id));
        if (use.shows_span()) return FormatSpan(SpanForRatio(value), 1);
        if (use.span) {
          return FormatRatio(value) + " \xc2\xb7 " +
                 FormatSpan(SpanForRatio(value), 0);
        }
        return FormatRatio(value);
      }
      if (s.unit.empty()) {
        std::snprintf(buf, sizeof(buf), "%.2f", value);
      } else {
        std::snprintf(buf, sizeof(buf), "%.*f %s",
                      s.unit == "dB" ? kLevelDecimals : 1, value,
                      s.unit.c_str());
      }
      return buf;
    case ParamKind::kOption: {
      const std::vector<std::string> labels =
          OptionLabels(BandTypeOf(values, id / kNumBandFields));
      if (labels.empty()) return "-";
      return labels[std::clamp(Int(value), 0,
                               static_cast<int>(labels.size()) - 1)];
    }
    case ParamKind::kSlot:
      break;
  }
  const std::optional<SlotMapping> m = MappingForSlotParam(values, id);
  if (!m) return "-";
  // A band tracking a Pitch group shows its frequency as a harmonic of the
  // note (D25).
  if (IsPitchTrackedX(values, id)) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "\xc3\x97%.3g f0",
                  SlotToPhysical(*m, value) / Tracker::kPitchRefHz);
    return buf;
  }
  return FormatSlotValue(*m, SlotToPhysical(*m, value));
}

std::string FormatSpan(double span_db, int decimals) {
  if (!std::isfinite(span_db)) return "\xe2\x88\x9e dB";
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.*f dB", decimals, span_db);
  return buf;
}

std::string FormatRatio(double ratio) {
  if (ratio >= kRatioInfinity) return "\xe2\x88\x9e:1";
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.1f:1", ratio);
  return buf;
}

std::optional<double> ParseRatio(const std::string& text) {
  if (text.find("inf") != std::string::npos ||
      text.find("\xe2\x88\x9e") != std::string::npos) {
    return kRatioInfinity;
  }
  const char* s = text.c_str();
  char* end = nullptr;
  const double v = std::strtod(s, &end);
  if (end == s || !std::isfinite(v)) return std::nullopt;
  return std::clamp(v, 1.0, kRatioInfinity);
}

RatioUse GroupRatioUse(const ParamValues& values, int group) {
  RatioUse use;
  const auto detect = static_cast<DetectMode>(
      Int(values[GroupParamId(group, GroupField::kDetect)]));
  if (!UsesGainComputer(detect)) return use;
  const bool spectral = detect == DetectMode::kSpectrum;
  for (int b = 0; b < kNumBands; ++b) {
    for (int slot = 0; slot < 2; ++slot) {
      const auto f = [&](BandField a, BandField bf) {
        return values[BandParamId(b, slot == 0 ? a : bf)];
      };
      if (f(BandField::kDynOn, BandField::kDynBOn) < 0.5 ||
          Int(f(BandField::kDynGroup, BandField::kDynBGroup)) != group) {
        continue;
      }
      const auto target = static_cast<DynTarget>(
          Int(f(BandField::kDynTarget, BandField::kDynBTarget)));
      if (target == DynTarget::kGain) {
        use.ratio = true;
      } else if (!spectral || target == DynTarget::kMorph) {
        use.span = true;
      }
    }
  }
  return use;
}

std::optional<double> ParseSlotText(const ParamValues& values, int id,
                                    const std::string& text) {
  if (ParamTable()[id].unit == kRatioUnit) {
    // A Span ("20 dB", or a bare number where the control shows a Span).
    const bool db = text.find("dB") != std::string::npos ||
                    text.find("db") != std::string::npos;
    const bool ratio = text.find(':') != std::string::npos;
    if (db || (!ratio &&
               GroupRatioUse(values, RatioGroup(id)).shows_span())) {
      if (text.find("inf") != std::string::npos ||
          text.find("\xe2\x88\x9e") != std::string::npos) {
        return 1.0;
      }
      char* end = nullptr;
      const double span = std::strtod(text.c_str(), &end);
      if (end == text.c_str() || !std::isfinite(span)) return std::nullopt;
      return RatioForSpan(span);
    }
    return ParseRatio(text);
  }
  if (ParamTable()[id].kind == ParamKind::kOption) {
    const std::vector<std::string> labels =
        OptionLabels(BandTypeOf(values, id / kNumBandFields));
    for (size_t i = 0; i < labels.size(); ++i) {
      if (labels[i] == text) return static_cast<double>(i);
    }
    // A bare number: an index ("1") or a slope ("24").
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || labels.empty()) return std::nullopt;
    for (size_t i = 0; i < labels.size(); ++i) {
      if (std::strtod(labels[i].c_str(), nullptr) == v) {
        return static_cast<double>(i);
      }
    }
    return std::clamp(std::round(v), 0.0,
                      static_cast<double>(labels.size() - 1));
  }
  const std::optional<SlotMapping> m = MappingForSlotParam(values, id);
  if (!m) return std::nullopt;
  // "x3", "3x" or "3 f0": the 3rd harmonic of a tracked note.
  if (IsPitchTrackedX(values, id) &&
      (text.find("\xc3\x97") != std::string::npos ||
       text.find_first_of("xX") != std::string::npos ||
       text.find("f0") != std::string::npos)) {
    const size_t start = text.find_first_of("0123456789.");
    if (start == std::string::npos) return std::nullopt;
    char* end = nullptr;
    const double n = std::strtod(text.c_str() + start, &end);
    if (!(n > 0.0)) return std::nullopt;
    return SlotFromPhysical(*m, n * Tracker::kPitchRefHz);
  }
  const std::optional<double> physical = ParseSlotValue(*m, text);
  if (!physical) return std::nullopt;
  return SlotFromPhysical(*m, *physical);
}

}  // namespace eeq
