#include "model/assignment_check.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "dsp/bands/vowel.h"
#include "dsp/dynamics/tracker.h"
#include "model/presets.h"
#include "model/slot_mapping.h"

namespace eeq::test {
namespace {

// Band 1's Dyn A on G1, with the given type, target, range and G1 Detect.
ParamValues Assign(BandType type, DynTarget target, double range,
                   DetectMode detect) {
  ParamValues v = DefaultParamValues();
  v[BandParamId(0, BandField::kType)] = static_cast<int>(type);
  v[BandParamId(0, BandField::kDynOn)] = 1.0;
  v[BandParamId(0, BandField::kDynGroup)] = 0;
  v[BandParamId(0, BandField::kDynTarget)] = static_cast<int>(target);
  v[BandParamId(0, BandField::kDynRange)] =
      SlotFromPhysical(DynRangeMapping(target), range);
  v[GroupParamId(0, GroupField::kDetect)] = static_cast<int>(detect);
  return v;
}

AssignmentStatus Status(BandType type, DynTarget target, double range,
                        DetectMode detect) {
  return CheckAssignment(Assign(type, target, range, detect), 0, 0).status;
}

}  // namespace

TEST_CASE("Assignment check: what works and what doesn't", "[assign]") {
  using S = AssignmentStatus;
  const DetectMode L = DetectMode::kLevel;
  // The usual ones work.
  REQUIRE(Status(BandType::kPeak, DynTarget::kGain, -6, L) == S::kOk);
  REQUIRE(Status(BandType::kPeak, DynTarget::kFreq, 1, L) == S::kOk);
  REQUIRE(Status(BandType::kLp, DynTarget::kGain, -6, L) == S::kOk);
  REQUIRE(Status(BandType::kNotch, DynTarget::kGain, 30, L) == S::kOk);
  REQUIRE(Status(BandType::kVocoder, DynTarget::kShape, -50,
                 DetectMode::kSpectrum) == S::kOk);
  REQUIRE(Status(BandType::kMatch, DynTarget::kShape, -100,
                 DetectMode::kSpectrum) == S::kOk);
  REQUIRE(Status(BandType::kHighShelf, DynTarget::kGain, -6,
                 DetectMode::kVowel) == S::kOk);  // Voicing.
  // Targets the band type ignores.
  REQUIRE(Status(BandType::kPeak, DynTarget::kMorph, 2, L) == S::kNoEffect);
  REQUIRE(Status(BandType::kPeak, DynTarget::kShape, 50, L) == S::kNoEffect);
  REQUIRE(Status(BandType::kGain, DynTarget::kFreq, 1, L) == S::kNoEffect);
  REQUIRE(Status(BandType::kNotch, DynTarget::kGain, -6, L) == S::kNoEffect);
  // A Vocoder's Shape needs a Spectrum group.
  const AssignmentCheck c = CheckAssignment(
      Assign(BandType::kVocoder, DynTarget::kShape, 100, L), 0, 0);
  REQUIRE(c.status == S::kNeedsDetect);
  REQUIRE(c.alert());
  REQUIRE(c.message.find("Spectrum") != std::string::npos);
  // Tracking ranges: exact is fine, anything else gets a note.
  const DetectMode P = DetectMode::kPitch, V = DetectMode::kVowel;
  REQUIRE(Status(BandType::kPeak, DynTarget::kFreq, 8, P) == S::kOk);
  REQUIRE(Status(BandType::kPeak, DynTarget::kFreq, 6, P) == S::kNote);
  REQUIRE(Status(BandType::kVowel, DynTarget::kMorph, 4, V) == S::kOk);
  REQUIRE(Status(BandType::kVowel, DynTarget::kMorph, 2, V) == S::kNote);
  REQUIRE(Status(BandType::kPeak, DynTarget::kFreq, VowelF2Octaves(), V) ==
          S::kOk);
  REQUIRE(Status(BandType::kMatch, DynTarget::kShape, 100, V) == S::kNote);
  // Off is never flagged.
  ParamValues v = Assign(BandType::kPeak, DynTarget::kMorph, 2, L);
  v[BandParamId(0, BandField::kDynOn)] = 0.0;
  REQUIRE(CheckAssignment(v, 0, 0).status == S::kOk);
}

TEST_CASE("No factory preset has an assignment that can't work", "[assign]") {
  for (const Preset& p : FactoryPresets()) {
    const ParamValues v = ValuesFromEngineParams(p.params);
    for (int b = 0; b < kNumBands; ++b) {
      for (int slot = 0; slot < 2; ++slot) {
        CAPTURE(p.name, b + 1, slot);
        const AssignmentCheck c = CheckAssignment(v, b, slot);
        CAPTURE(c.message);
        REQUIRE(c.status == AssignmentStatus::kOk);
      }
    }
  }
}

TEST_CASE("Connect picks the useful target for the Detect mode", "[assign]") {
  auto connect = [](BandType type, DetectMode detect) {
    ParamValues v = DefaultParamValues();
    v[BandParamId(2, BandField::kType)] = static_cast<int>(type);
    v[GroupParamId(1, GroupField::kDetect)] = static_cast<int>(detect);
    // The edits are normalized; enums and bools hold plain values here.
    for (const auto& [id, value] : ConnectEdits(v, 2, 0, 1)) {
      const ParamSpec& s = ParamTable()[id];
      const bool plain =
          s.kind == ParamKind::kEnum || s.kind == ParamKind::kBool;
      v[id] = plain ? std::round(s.min + value * (s.max - s.min)) : value;
    }
    return v;
  };
  auto target = [](const ParamValues& v) {
    return static_cast<DynTarget>(
        static_cast<int>(v[BandParamId(2, BandField::kDynTarget)]));
  };
  auto range = [&](const ParamValues& v) {
    return SlotToPhysical(DynRangeMapping(target(v)),
                          v[BandParamId(2, BandField::kDynRange)]);
  };
  // Pitch: the band tracks the fundamental.
  ParamValues v = connect(BandType::kPeak, DetectMode::kPitch);
  REQUIRE(target(v) == DynTarget::kFreq);
  REQUIRE(range(v) == Tracker::kPitchOctaves);
  REQUIRE(std::abs(SlotToPhysical(*SlotMappingFor(BandType::kPeak, Slot::kX),
                                  v[BandParamId(2, BandField::kX)]) -
                   Tracker::kPitchRefHz) < 0.01);
  // Vowel: a Vowel band follows the vowel; a Peak its formant; a shelf
  // applies while voiced.
  v = connect(BandType::kVowel, DetectMode::kVowel);
  REQUIRE((target(v) == DynTarget::kMorph && range(v) == kVowelMorphMax));
  v = connect(BandType::kPeak, DetectMode::kVowel);
  REQUIRE(target(v) == DynTarget::kFreq);
  REQUIRE(std::abs(range(v) - VowelF2Octaves()) < 0.01);
  v = connect(BandType::kHighShelf, DetectMode::kVowel);
  REQUIRE(target(v) == DynTarget::kGain);
  // Level: Gain; a Match band's amount eases off.
  REQUIRE(target(connect(BandType::kPeak, DetectMode::kLevel)) ==
          DynTarget::kGain);
  v = connect(BandType::kMatch, DetectMode::kLevel);
  REQUIRE((target(v) == DynTarget::kShape && range(v) == -100.0));
  // Every connection checks out.
  for (int t = 0; t < kNumBandTypes; ++t) {
    for (int d = 0; d <= static_cast<int>(DetectMode::kSpectrum); ++d) {
      const ParamValues c =
          connect(static_cast<BandType>(t), static_cast<DetectMode>(d));
      CAPTURE(t, d, CheckAssignment(c, 2, 0).message);
      REQUIRE(!CheckAssignment(c, 2, 0).alert());
    }
  }
}

TEST_CASE("A pitch-tracked band's Freq reads as a harmonic", "[assign]") {
  const Preset* harmonic = nullptr;
  for (const Preset& p : FactoryPresets()) {
    if (p.name == "Harmonic EQ") harmonic = &p;
  }
  REQUIRE(harmonic != nullptr);
  const ParamValues v = ValuesFromEngineParams(harmonic->params);
  const int x2 = BandParamId(1, BandField::kX);  // Band 2: harmonic 2.
  REQUIRE(TracksPitch(v, 1));
  REQUIRE(FormatParamValue(v, x2, v[x2]) == "\xc3\x97" "2 f0");
  const std::optional<double> third = ParseSlotText(v, x2, "x3");
  REQUIRE(third.has_value());
  REQUIRE(std::abs(SlotToPhysical(*SlotMappingFor(BandType::kPeak, Slot::kX),
                                  *third) -
                   3.0 * Tracker::kPitchRefHz) < 0.01);
  // A plain frequency still parses as Hz, and an untracked band shows Hz.
  REQUIRE(ParseSlotText(v, x2, "100 Hz").has_value());
  const ParamValues d = DefaultParamValues();
  REQUIRE(FormatParamValue(d, x2, d[x2]).find("f0") == std::string::npos);
}

}  // namespace eeq::test
