#include "model/engine_params_json.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

#include "dsp/bands/match.h"
#include "model/param_table.h"

namespace eeq {
namespace {

using nlohmann::json;

const std::pair<const char*, BandType> kBandTypes[] = {
    {"Peak", BandType::kPeak},
    {"LowShelf", BandType::kLowShelf},
    {"HighShelf", BandType::kHighShelf},
    {"BandShelf", BandType::kBandShelf},
    {"LP", BandType::kLp},
    {"HP", BandType::kHp},
    {"Notch", BandType::kNotch},
    {"BP", BandType::kBp},
    {"Tilt", BandType::kTilt},
    {"FletcherMunson", BandType::kFletcherMunson},
    {"Vowel", BandType::kVowel},
    {"VintageLow", BandType::kVintageLow},
    {"VintageHigh", BandType::kVintageHigh},
    {"Comb", BandType::kComb},
    {"Vocoder", BandType::kVocoder},
    {"Gain", BandType::kGain},
    {"Match", BandType::kMatch}};
const std::pair<const char*, DynTarget> kDynTargets[] = {
    {"Gain", DynTarget::kGain},
    {"Freq", DynTarget::kFreq},
    {"Morph", DynTarget::kMorph},
    {"Shape", DynTarget::kShape}};
const std::pair<const char*, Chan> kChans[] = {{"Stereo", Chan::kStereo},
                                               {"Left", Chan::kLeft},
                                               {"Right", Chan::kRight},
                                               {"Mid", Chan::kMid},
                                               {"Side", Chan::kSide}};
const std::pair<const char*, VowelWeighting> kWeightings[] = {
    {"Natural", VowelWeighting::kNatural}, {"Flat", VowelWeighting::kFlat}};
const std::pair<const char*, FilterSlope> kSlopes[] = {
    {"6", FilterSlope::k6},   {"12", FilterSlope::k12},
    {"18", FilterSlope::k18}, {"24", FilterSlope::k24},
    {"36", FilterSlope::k36}, {"48", FilterSlope::k48}};
// An LP or HP without a slope is 12 dB/oct; a Peak without a Q mode is
// Proportional.
constexpr FilterSlope kDefaultSlope = FilterSlope::k12;
constexpr PeakQ kDefaultPeakQ = PeakQ::kProportional;
const std::pair<const char*, PeakQ> kPeakQs[] = {
    {"Constant", PeakQ::kConstant}, {"Proportional", PeakQ::kProportional}};
const std::pair<const char*, CombHarmonics> kCombHarmonics[] = {
    {"All", CombHarmonics::kAll},
    {"Odd", CombHarmonics::kOdd},
    {"Even", CombHarmonics::kEven}};
const std::pair<const char*, VocoderMode> kVocoderModes[] = {
    {"Level", VocoderMode::kLevel}, {"Shape", VocoderMode::kShape}};
const std::pair<const char*, VintageAtten> kVintageAttens[] = {
    {"5k", VintageAtten::k5k},
    {"10k", VintageAtten::k10k},
    {"20k", VintageAtten::k20k}};
const std::pair<const char*, DetectorInput> kInputs[] = {
    {"InternalDry", DetectorInput::kInternalDry},
    {"InternalBandSum", DetectorInput::kInternalBandSum},
    {"ExternalSC", DetectorInput::kExternalSc}};
const std::pair<const char*, ScFilter> kScFilters[] = {
    {"Off", ScFilter::kOff},   {"BP", ScFilter::kBp},
    {"LP", ScFilter::kLp},     {"HP", ScFilter::kHp},
    {"Tilt", ScFilter::kTilt}, {"KWeight", ScFilter::kKWeight}};
const std::pair<const char*, DetectMode> kDetectModes[] = {
    {"Level", DetectMode::kLevel},
    {"Transient", DetectMode::kTransient},
    {"Vowel", DetectMode::kVowel},
    {"Pitch", DetectMode::kPitch},
    {"Spectrum", DetectMode::kSpectrum}};
const std::pair<const char*, TriggerMode> kModes[] = {
    {"Above", TriggerMode::kAbove}, {"Below", TriggerMode::kBelow}};
const std::pair<const char*, OutputMode> kOutputModes[] = {
    {"Normal", OutputMode::kNormal},
    {"SplitLR", OutputMode::kSplitLr},
    {"Split", OutputMode::kSplit},
    {"Residual", OutputMode::kResidual}};

template <typename E, size_t N>
void ReadEnum(const json& j, const char* key,
              const std::pair<const char*, E> (&names)[N], E& out) {
  if (!j.contains(key)) return;
  const std::string s = j.at(key).get<std::string>();
  for (const auto& [name, value] : names) {
    if (s == name) {
      out = value;
      return;
    }
  }
  throw std::runtime_error(std::string("bad value for ") + key + ": " + s);
}

template <typename E, size_t N>
void WriteEnum(json& j, const char* key,
               const std::pair<const char*, E> (&names)[N], E value,
               E default_value) {
  if (value == default_value) return;
  for (const auto& [name, v] : names) {
    if (v == value) {
      j[key] = name;
      return;
    }
  }
}

template <typename T>
void Read(const json& j, const char* key, T& out) {
  if (j.contains(key)) out = j.at(key).get<T>();
}

template <typename T>
void Write(json& j, const char* key, T value, T default_value) {
  if (value != default_value) j[key] = value;
}

}  // namespace

void ApplyEngineParamsJson(const json& j, EngineParams& p) {
  if (j.contains("global")) {
    const json& g = j["global"];
    GlobalParams& gp = p.global;
    ReadEnum(g, "outputMode", kOutputModes, gp.output_mode);
    Read(g, "globalScale", gp.global_scale);
    Read(g, "delta", gp.delta);
    Read(g, "bypass", gp.bypass);
    Read(g, "outputGainDb", gp.output_gain_db);
    Read(g, "lookaheadMs", gp.lookahead_ms);
  }
  if (j.contains("groups")) {
    for (size_t i = 0; i < j["groups"].size() && i < kNumGroups; ++i) {
      const json& g = j["groups"][i];
      GroupParams& gp = p.groups[i];
      ReadEnum(g, "detect", kDetectModes, gp.detect);
      ReadEnum(g, "input", kInputs, gp.input);
      ReadEnum(g, "scFilter", kScFilters, gp.sc_filter);
      ReadEnum(g, "mode", kModes, gp.mode);
      Read(g, "scHz", gp.sc_hz);
      Read(g, "scListen", gp.sc_listen);
      Read(g, "rmsWindowMs", gp.rms_window_ms);
      // An older file's Alpha: at 0.5 and up, a level group was mostly
      // transient detection (Transient since D23).
      if (g.contains("alpha") && gp.detect == DetectMode::kLevel) {
        double alpha = 0.0;
        Read(g, "alpha", alpha);
        if (alpha >= 0.5) gp.detect = DetectMode::kTransient;
      }
      Read(g, "link", gp.link);
      Read(g, "thresholdDb", gp.threshold_db);
      Read(g, "riseDb", gp.rise_db);
      if (g.contains("ratio") && g["ratio"] == "inf") {
        gp.ratio = kRatioInfinity;
      } else {
        Read(g, "ratio", gp.ratio);
      }
      Read(g, "kneeDb", gp.knee_db);
      // An older file's Span, where it gives no Ratio (they're one control
      // now, D22).
      if (!g.contains("ratio") && g.contains("spanDb")) {
        double span_db = 20.0;
        Read(g, "spanDb", span_db);
        gp.ratio = RatioForSpan(span_db);
      }
      Read(g, "hysteresisDb", gp.hysteresis_db);
      Read(g, "attackMs", gp.attack_ms);
      Read(g, "holdMs", gp.hold_ms);
      Read(g, "releaseMs", gp.release_ms);
    }
  }
  if (j.contains("bands")) {
    for (size_t i = 0; i < j["bands"].size() && i < kNumBands; ++i) {
      const json& b = j["bands"][i];
      BandParams& bp = p.bands[i];
      ReadEnum(b, "type", kBandTypes, bp.type);
      ReadEnum(b, "dynTarget", kDynTargets, bp.dyn_target);
      ReadEnum(b, "chan", kChans, bp.chan);
      if (bp.type == BandType::kPeak) {
        auto q = kDefaultPeakQ;
        ReadEnum(b, "qMode", kPeakQs, q);
        bp.option = static_cast<int>(q);
      } else if (bp.type == BandType::kVowel) {
        auto weighting = static_cast<VowelWeighting>(bp.option);
        ReadEnum(b, "weighting", kWeightings, weighting);
        bp.option = static_cast<int>(weighting);
      } else if (bp.type == BandType::kLp || bp.type == BandType::kHp) {
        auto slope = kDefaultSlope;
        ReadEnum(b, "slope", kSlopes, slope);
        bp.option = static_cast<int>(slope);
      } else if (bp.type == BandType::kVintageHigh) {
        auto atten = static_cast<VintageAtten>(bp.option);
        ReadEnum(b, "attenSel", kVintageAttens, atten);
        bp.option = static_cast<int>(atten);
      } else if (bp.type == BandType::kComb) {
        auto harmonics = static_cast<CombHarmonics>(bp.option);
        ReadEnum(b, "harmonics", kCombHarmonics, harmonics);
        bp.option = static_cast<int>(harmonics);
      } else if (bp.type == BandType::kVocoder) {
        auto mode = static_cast<VocoderMode>(bp.option);
        ReadEnum(b, "mode", kVocoderModes, mode);
        bp.option = static_cast<int>(mode);
      }
      Read(b, "x", bp.x);
      Read(b, "y", bp.y);
      Read(b, "z", bp.z);
      Read(b, "dynGroup", bp.dyn_group);
      Read(b, "dynRange", bp.dyn_range);
      Read(b, "dynMakeup", bp.dyn_makeup);
      ReadEnum(b, "dynBTarget", kDynTargets, bp.dyn_b_target);
      Read(b, "dynBGroup", bp.dyn_b_group);
      Read(b, "dynBRange", bp.dyn_b_range);
      Read(b, "bypass", bp.bypass);
      Read(b, "solo", bp.solo);
      if (const auto m = b.find("match"); m != b.end()) {
        const std::optional<MatchCurve> curve = MatchCurveFromJson(*m);
        if (!curve) throw std::runtime_error("bad match curve");
        p.match[i] = *curve;
      }
    }
  }
}

EngineParams ParseEngineParams(const json& j) {
  EngineParams p;
  ApplyEngineParamsJson(j, p);
  const EngineParams defaults = BuildEngineParams(DefaultParamValues(), false);
  for (int b = 0; b < kNumBands; ++b) {
    BandParams& bp = p.bands[b];
    // A band left out is the default layout's band, bypassed.
    if (bp.type == BandType::kOff) {
      bp = defaults.bands[b];
      bp.bypass = true;
      continue;
    }
    // A range with no group follows the band's default group.
    if (bp.dyn_group < 0 && bp.dyn_range != 0.0) {
      bp.dyn_group = DefaultDynGroup(b);
    }
    if (bp.dyn_b_group < 0 && bp.dyn_b_range != 0.0) {
      bp.dyn_b_group = DefaultDynGroup(b);
    }
  }
  return p;
}

json EngineParamsToJson(const EngineParams& p) {
  json out = json::object();

  json g = json::object();
  const GlobalParams gd{};
  WriteEnum(g, "outputMode", kOutputModes, p.global.output_mode,
            gd.output_mode);
  Write(g, "globalScale", p.global.global_scale, gd.global_scale);
  Write(g, "delta", p.global.delta, gd.delta);
  Write(g, "bypass", p.global.bypass, gd.bypass);
  Write(g, "outputGainDb", p.global.output_gain_db, gd.output_gain_db);
  Write(g, "lookaheadMs", p.global.lookahead_ms, gd.lookahead_ms);
  if (!g.empty()) out["global"] = g;

  json groups = json::array();
  const GroupParams d{};
  for (const GroupParams& gp : p.groups) {
    json j = json::object();
    WriteEnum(j, "detect", kDetectModes, gp.detect, d.detect);
    WriteEnum(j, "input", kInputs, gp.input, d.input);
    WriteEnum(j, "scFilter", kScFilters, gp.sc_filter, d.sc_filter);
    WriteEnum(j, "mode", kModes, gp.mode, d.mode);
    Write(j, "scHz", gp.sc_hz, d.sc_hz);
    Write(j, "scListen", gp.sc_listen, d.sc_listen);
    Write(j, "rmsWindowMs", gp.rms_window_ms, d.rms_window_ms);
    Write(j, "link", gp.link, d.link);
    Write(j, "thresholdDb", gp.threshold_db, d.threshold_db);
    Write(j, "riseDb", gp.rise_db, d.rise_db);
    if (gp.ratio >= kRatioInfinity) {
      j["ratio"] = "inf";
    } else {
      Write(j, "ratio", gp.ratio, d.ratio);
    }
    Write(j, "kneeDb", gp.knee_db, d.knee_db);
    Write(j, "hysteresisDb", gp.hysteresis_db, d.hysteresis_db);
    Write(j, "attackMs", gp.attack_ms, d.attack_ms);
    Write(j, "holdMs", gp.hold_ms, d.hold_ms);
    Write(j, "releaseMs", gp.release_ms, d.release_ms);
    groups.push_back(j);
  }
  while (!groups.empty() && groups.back().empty())
    groups.erase(groups.size() - 1);
  if (!groups.empty()) out["groups"] = groups;

  json bands = json::array();
  const BandParams bd{};
  for (int b = 0; b < kNumBands; ++b) {
    const BandParams& bp = p.bands[b];
    json j = json::object();
    if (bp.type != BandType::kOff) {
      WriteEnum(j, "type", kBandTypes, bp.type, bd.type);
      j["x"] = bp.x;
      j["y"] = bp.y;
      j["z"] = bp.z;
      if (bp.type == BandType::kPeak) {
        WriteEnum(j, "qMode", kPeakQs, static_cast<PeakQ>(bp.option),
                  kDefaultPeakQ);
      } else if (bp.type == BandType::kVowel) {
        WriteEnum(j, "weighting", kWeightings,
                  static_cast<VowelWeighting>(bp.option),
                  static_cast<VowelWeighting>(bd.option));
      } else if (bp.type == BandType::kLp || bp.type == BandType::kHp) {
        WriteEnum(j, "slope", kSlopes, static_cast<FilterSlope>(bp.option),
                  kDefaultSlope);
      } else if (bp.type == BandType::kVintageHigh) {
        WriteEnum(j, "attenSel", kVintageAttens,
                  static_cast<VintageAtten>(bp.option),
                  static_cast<VintageAtten>(bd.option));
      } else if (bp.type == BandType::kComb) {
        WriteEnum(j, "harmonics", kCombHarmonics,
                  static_cast<CombHarmonics>(bp.option),
                  static_cast<CombHarmonics>(bd.option));
      } else if (bp.type == BandType::kVocoder) {
        WriteEnum(j, "mode", kVocoderModes, static_cast<VocoderMode>(bp.option),
                  static_cast<VocoderMode>(bd.option));
      }
      // An assignment is on when it names its group.
      Write(j, "dynGroup", bp.dyn_group, -1);
      WriteEnum(j, "dynTarget", kDynTargets, bp.dyn_target, bd.dyn_target);
      Write(j, "dynRange", bp.dyn_range, bd.dyn_range);
      Write(j, "dynMakeup", bp.dyn_makeup, bd.dyn_makeup);
      Write(j, "dynBGroup", bp.dyn_b_group, -1);
      WriteEnum(j, "dynBTarget", kDynTargets, bp.dyn_b_target, bd.dyn_b_target);
      Write(j, "dynBRange", bp.dyn_b_range, bd.dyn_b_range);
      WriteEnum(j, "chan", kChans, bp.chan, bd.chan);
      Write(j, "bypass", bp.bypass, bd.bypass);
      Write(j, "solo", bp.solo, bd.solo);
      if (p.match[b].loaded()) j["match"] = MatchCurveToJson(p.match[b]);
    }
    bands.push_back(j);
  }
  while (!bands.empty() && bands.back().empty()) bands.erase(bands.size() - 1);
  if (!bands.empty()) out["bands"] = bands;
  return out;
}

json MatchCurveToJson(const MatchCurve& curve) {
  json db = json::array();
  for (float v : curve.db) db.push_back(std::round(v * 100.0) / 100.0);
  json j = {{"name", std::string(curve.name.data())}, {"db", db}};
  if (curve.inverted) j["inverted"] = true;
  return j;
}

std::optional<MatchCurve> MatchCurveFromJson(const json& j) {
  if (!j.is_object()) return std::nullopt;
  const auto name = j.find("name");
  const auto db = j.find("db");
  if (name == j.end() || !name->is_string() || name->get<std::string>().empty() ||
      db == j.end() || !db->is_array() || db->size() != kMatchBands) {
    return std::nullopt;
  }
  MatchShape shape{};
  for (int i = 0; i < kMatchBands; ++i) {
    const json& v = (*db)[i];
    if (!v.is_number() || !std::isfinite(v.get<double>())) return std::nullopt;
    shape[i] = static_cast<float>(
        std::clamp(v.get<double>(), -kMatchMaxDb, kMatchMaxDb));
  }
  MatchCurve curve;
  SetMatchCurve(curve, name->get<std::string>().c_str(), shape);
  const auto inverted = j.find("inverted");
  curve.inverted = inverted != j.end() && inverted->is_boolean() &&
                   inverted->get<bool>();
  return curve;
}

}  // namespace eeq
