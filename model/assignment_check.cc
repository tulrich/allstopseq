#include "model/assignment_check.h"

#include <cmath>
#include <cstdio>

#include "dsp/bands/vowel.h"
#include "dsp/dynamics/tracker.h"
#include "model/slot_mapping.h"

namespace eeq {
namespace {

int Int(double v) { return static_cast<int>(std::lround(v)); }

const std::string& TypeName(BandType type) {
  return ParamTable()[BandParamId(0, BandField::kType)]
      .enum_labels[static_cast<size_t>(type)];
}

const char* TargetName(DynTarget target) {
  switch (target) {
    case DynTarget::kGain:
      return "Gain";
    case DynTarget::kFreq:
      return "Freq";
    case DynTarget::kMorph:
      return "Morph";
    case DynTarget::kShape:
      return "Shape";
  }
  return "";
}

// The targets that do something on `type`, for "use ... instead".
std::string UsefulTargets(BandType type) {
  std::string list;
  for (DynTarget t : {DynTarget::kGain, DynTarget::kFreq, DynTarget::kMorph,
                      DynTarget::kShape}) {
    if (!TargetAffects(type, t)) continue;
    if (!list.empty()) list += " or ";
    list += TargetName(t);
  }
  return list;
}

std::string Signed(double v, const char* unit, int decimals = 2) {
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%+.*f%s%s", decimals, v, *unit ? " " : "",
                unit);
  return buf;
}

bool Near(double a, double b) { return std::abs(a - b) < 0.02; }

}  // namespace

bool TargetAffects(BandType type, DynTarget target) {
  if (type == BandType::kOff) return false;
  switch (target) {
    case DynTarget::kGain:
      return true;  // LP and HP: their level; Notch: its depth.
    case DynTarget::kFreq:
      return type != BandType::kGain && type != BandType::kFletcherMunson;
    case DynTarget::kMorph:
      return type == BandType::kVowel || type == BandType::kBandShelf ||
             type == BandType::kTilt;
    case DynTarget::kShape:
      return type == BandType::kVocoder || type == BandType::kMatch;
  }
  return false;
}

std::optional<double> TrackingRange(BandType type, DetectMode detect,
                                    DynTarget target) {
  if (detect == DetectMode::kPitch && target == DynTarget::kFreq &&
      type != BandType::kVowel) {
    return Tracker::kPitchOctaves;
  }
  if (detect == DetectMode::kVowel) {
    if (target == DynTarget::kMorph && type == BandType::kVowel) {
      return kVowelMorphMax;
    }
    if (target == DynTarget::kFreq && type != BandType::kVowel) {
      return VowelF2Octaves();
    }
  }
  return std::nullopt;
}

AssignmentCheck CheckAssignment(const ParamValues& v, int band, int slot) {
  const bool a = slot == 0;
  auto at = [&](BandField fa, BandField fb) {
    return v[BandParamId(band, a ? fa : fb)];
  };
  AssignmentCheck c;
  if (at(BandField::kDynOn, BandField::kDynBOn) < 0.5) return c;
  const auto type =
      static_cast<BandType>(Int(v[BandParamId(band, BandField::kType)]));
  if (type == BandType::kOff) return c;
  const auto target = static_cast<DynTarget>(
      Int(at(BandField::kDynTarget, BandField::kDynBTarget)));
  const int group = Int(at(BandField::kDynGroup, BandField::kDynBGroup));
  if (group < 0 || group >= kNumGroups) return c;
  const double range = SlotToPhysical(
      DynRangeMapping(target), at(BandField::kDynRange, BandField::kDynBRange));
  const auto detect = static_cast<DetectMode>(
      Int(v[GroupParamId(group, GroupField::kDetect)]));
  const std::string g = "G" + std::to_string(group + 1);

  if (!TargetAffects(type, target)) {
    c.status = AssignmentStatus::kNoEffect;
    c.message = std::string(TargetName(target)) + " has no effect on a " +
                TypeName(type) + " band. Use " + UsefulTargets(type) +
                " instead.";
    return c;
  }
  if (type == BandType::kNotch && target == DynTarget::kGain && range < 0.0) {
    c.status = AssignmentStatus::kNoEffect;
    c.message =
        "A Notch is at full depth already: a negative Max has no effect. A "
        "positive one fills it in (+60 dB is flat).";
    return c;
  }
  if (type == BandType::kVocoder && target == DynTarget::kShape &&
      detect != DetectMode::kSpectrum) {
    c.status = AssignmentStatus::kNeedsDetect;
    c.message = "A Vocoder's Shape follows a Spectrum group: set " + g +
                "'s Detect to Spectrum.";
    return c;
  }

  // Works; note ranges that probably don't do what's meant.
  if (const std::optional<double> track =
          TrackingRange(type, detect, target)) {
    if (range != 0.0 && !Near(range, *track)) {
      const bool freq = target == DynTarget::kFreq;
      const char* unit = freq ? "oct" : "";
      const char* what = detect == DetectMode::kPitch ? "the note"
                         : freq                       ? "the sung formant"
                                                      : "the sung vowel";
      c.status = AssignmentStatus::kNote;
      c.message = "At " + Signed(range, unit) + " the band moves with " +
                  what + " without tracking it; " + Signed(*track, unit) +
                  " tracks it.";
    }
    return c;
  }
  if ((detect == DetectMode::kVowel || detect == DetectMode::kPitch) &&
      target != DynTarget::kGain) {
    c.status = AssignmentStatus::kNote;
    c.message = std::string(TargetName(target)) + " follows " +
                (detect == DetectMode::kPitch
                     ? "the note's place in 8 octaves from 27.5 Hz"
                     : "which vowel is sung (none at OO, full at EE)") +
                ", not its level.";
  }
  return c;
}

bool TracksPitch(const ParamValues& v, int band) {
  const auto type =
      static_cast<BandType>(Int(v[BandParamId(band, BandField::kType)]));
  for (int slot = 0; slot < 2; ++slot) {
    const bool a = slot == 0;
    auto at = [&](BandField fa, BandField fb) {
      return v[BandParamId(band, a ? fa : fb)];
    };
    if (at(BandField::kDynOn, BandField::kDynBOn) < 0.5) continue;
    const auto target = static_cast<DynTarget>(
        Int(at(BandField::kDynTarget, BandField::kDynBTarget)));
    const int group = Int(at(BandField::kDynGroup, BandField::kDynBGroup));
    if (target != DynTarget::kFreq || group < 0 || group >= kNumGroups) {
      continue;
    }
    const auto detect = static_cast<DetectMode>(
        Int(v[GroupParamId(group, GroupField::kDetect)]));
    const std::optional<double> track = TrackingRange(type, detect, target);
    if (!track || detect != DetectMode::kPitch) continue;
    const double range =
        SlotToPhysical(DynRangeMapping(target),
                       at(BandField::kDynRange, BandField::kDynBRange));
    if (Near(range, *track)) return true;
  }
  return false;
}

ConnectDefaults DefaultConnection(BandType type, int option,
                                  DetectMode detect) {
  ConnectDefaults d;
  const bool vocoder = type == BandType::kVocoder;
  const bool match = type == BandType::kMatch;
  switch (detect) {
    case DetectMode::kSpectrum:
      if (vocoder) {
        // Level ducks where the source is loud; Shape takes it on.
        d.target = DynTarget::kShape;
        d.range = option == static_cast<int>(VocoderMode::kLevel) ? -50.0
                                                                  : 100.0;
        return d;
      }
      break;
    case DetectMode::kVowel:
      if (type == BandType::kVowel) {
        d.target = DynTarget::kMorph;
        d.range = kVowelMorphMax;
        return d;
      }
      if (type == BandType::kPeak || type == BandType::kBp) {
        d.target = DynTarget::kFreq;
        d.range = VowelF2Octaves();
        return d;
      }
      return d;  // Gain: applied while voiced (D24).
    case DetectMode::kPitch:
      switch (type) {
        case BandType::kPeak:
        case BandType::kBp:
        case BandType::kNotch:
        case BandType::kLp:
        case BandType::kHp:
        case BandType::kComb:
          d.target = DynTarget::kFreq;
          d.range = Tracker::kPitchOctaves;
          d.x = Tracker::kPitchRefHz;  // Harmonic 1: the fundamental.
          return d;
        default:
          return d;  // Gain: applied while voiced.
      }
    case DetectMode::kLevel:
    case DetectMode::kTransient:
      break;
  }
  // A Match band's amount eases off as the group fires.
  if (match) {
    d.target = DynTarget::kShape;
    d.range = -100.0;
  }
  return d;
}

}  // namespace eeq
