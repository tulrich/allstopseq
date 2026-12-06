// The Match band type (PLAN.md Phase 2 item 11).

#include "dsp/bands/match.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <complex>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <vector>

#include "dsp/common/math.h"
#include "dsp/engine/engine.h"
#include "model/band_clipboard.h"
#include "model/engine_params_json.h"
#include "model/match_curve.h"
#include "model/preset_library.h"
#include "model/state.h"
#include "model/wav.h"
#include "tests/test_util.h"

namespace eeq::test {
namespace {

constexpr double kFs = 48000.0;

MatchShape ShapeOf(const std::function<double(double)>& db) {
  MatchShape s{};
  for (int i = 0; i < kMatchBands; ++i)
    s[i] = static_cast<float>(db(MatchBandHz(i)));
  return s;
}

double Rms(const Stereo& a, size_t from) {
  double sum = 0.0;
  for (size_t i = from; i < a.size(); ++i) sum += double(a.l[i]) * a.l[i];
  return std::sqrt(sum / (a.size() - from));
}

double DesignDb(const BandDesign& d, double hz) {
  return 20.0 * std::log10(std::abs(BandResponse(d, hz, kFs)));
}

// RMS and max dB error of `d` against `target`, 30 Hz - 16 kHz, at 48
// points per octave.
struct Error {
  double rms = 0.0, max = 0.0;
};
Error ErrorOf(const BandDesign& d, const std::function<double(double)>& target) {
  Error e;
  int n = 0;
  for (double hz = 30.0; hz <= 16000.0; hz *= std::exp2(1.0 / 48.0)) {
    const double err = DesignDb(d, hz) - target(hz);
    e.rms += err * err;
    e.max = std::max(e.max, std::abs(err));
    ++n;
  }
  e.rms = std::sqrt(e.rms / n);
  return e;
}

// A small speaker: 12 dB/oct below 150 Hz, 10 dB/oct above 6 kHz, a
// presence bump.
double SmallSpeaker(double hz) {
  return -12.0 * std::max(0.0, std::log2(150.0 / hz)) -
         10.0 * std::max(0.0, std::log2(hz / 6000.0)) +
         4.0 * std::exp(-std::pow(std::log2(hz / 2500.0) / 0.3, 2.0));
}

double Tilt(double hz) { return 3.0 * std::log2(hz / 1000.0); }

MatchCurve Curve(const std::function<double(double)>& db) {
  MatchCurve c;
  SetMatchCurve(c, "test", ShapeOf(db));
  return c;
}

}  // namespace

TEST_CASE("Match fits smooth curves", "[match]") {
  // The speaker's slopes pass the bells' +-30 dB at the ends of the range.
  auto speaker = [](double hz) { return std::max(SmallSpeaker(hz), -28.0); };
  for (const auto& target : std::vector<std::function<double(double)>>{
           [](double) { return 6.0; }, Tilt, speaker}) {
    const MatchCurve c = Curve(target);
    const Error e =
        ErrorOf(DesignMatch(c, 1.0, 100.0, 30.0, 0.0, kFs), target);
    CAPTURE(e.rms, e.max);
    REQUIRE(e.rms < 0.3);
    REQUIRE(e.max < 1.0);
  }
}

TEST_CASE("Match amount, shift, max boost and level", "[match]") {
  const MatchCurve c = Curve(Tilt);
  // Half the amount is half the dB; a negative amount inverts.
  Error e = ErrorOf(DesignMatch(c, 1.0, 50.0, 30.0, 0.0, kFs),
                    [](double hz) { return 0.5 * Tilt(hz); });
  REQUIRE(e.max < 0.6);
  e = ErrorOf(DesignMatch(c, 1.0, -100.0, 30.0, 0.0, kFs),
              [](double hz) { return -Tilt(hz); });
  REQUIRE(e.max < 1.0);
  // Shift 2: the curve an octave up.
  const BandDesign up = DesignMatch(c, 2.0, 100.0, 30.0, 0.0, kFs);
  for (double hz : {200.0, 1000.0, 4000.0})
    REQUIRE(std::abs(DesignDb(up, 2.0 * hz) - Tilt(hz)) < 0.6);
  // Max Boost clamps the bells' boosts (cuts pass).
  const MatchCurve bump = Curve([](double hz) {
    return 18.0 * std::exp(-std::pow(std::log2(hz / 1000.0), 2.0));
  });
  const BandDesign capped = DesignMatch(bump, 1.0, 100.0, 6.0, 0.0, kFs);
  double peak = -100.0;
  for (double hz = 30.0; hz < 16000.0; hz *= 1.02)
    peak = std::max(peak, DesignDb(capped, hz));
  CAPTURE(peak);
  REQUIRE(std::abs(peak - 6.0) < 1.0);
  REQUIRE(DesignDb(capped, 1000.0) < DesignDb(
                                         DesignMatch(bump, 1.0, 100.0,
                                                     30.0, 0.0, kFs),
                                         1000.0) - 4.0);
  // Level is broadband.
  const BandDesign loud = DesignMatch(c, 1.0, 0.0, 30.0, 6.0, kFs);
  REQUIRE(std::abs(DesignDb(loud, 100.0) - 6.0) < 1e-6);
  REQUIRE(std::abs(DesignDb(loud, 5000.0) - 6.0) < 1e-6);
}

TEST_CASE("MatchDesigner redesigns only on change", "[match]") {
  const MatchCurve c = Curve(Tilt);
  MatchDesigner d;
  d.Prepare(kFs);
  REQUIRE(d.Update(c, 1.0, 100.0, 12.0, 0.0));
  REQUIRE_FALSE(d.Update(c, 1.0, 100.0, 12.0, 0.0));
  REQUIRE(d.Update(c, 1.0, 90.0, 12.0, 0.0));
  REQUIRE(d.Update(c, 1.1, 90.0, 12.0, 0.0));
  REQUIRE(d.Update(c, 1.1, 90.0, 12.0, 1.0));
  // The cached design is the one designed from scratch.
  const BandDesign fresh = DesignMatch(c, 1.1, 90.0, 12.0, 1.0, kFs);
  for (double hz : {50.0, 1000.0, 15000.0})
    REQUIRE(std::abs(DesignDb(d.design(), hz) - DesignDb(fresh, hz)) < 1e-9);
}

TEST_CASE("An impulse response loads back as its band's curve", "[match]") {
  // A Peak and a low shelf, rendered to an impulse response.
  EngineParams p;
  p.bands[0] = {BandType::kPeak, 1000.0, 6.0, 1.0};
  p.bands[1] = {BandType::kLowShelf, 120.0, -5.0, 0.7};
  const auto e = std::make_unique<Engine>();
  e->SetParams(p);
  e->Prepare(kFs);
  Stereo impulse(48000);
  impulse.l[0] = impulse.r[0] = 1.0f;
  const Stereo ir = Run(*e, impulse);
  const std::optional<MatchShape> shape = MatchShapeFromImpulse(ir.l, kFs);
  REQUIRE(shape);
  const MatchCurve c = [&] {
    MatchCurve m;
    SetMatchCurve(m, "ir", *shape);
    return m;
  }();
  // The original chain, normalized as the curve is.
  auto chain = [&](double hz) {
    double db = 0.0;
    for (int b : {0, 1}) {
      const BandDesign d = DesignBand(p.bands[b].type, p.bands[b].x,
                                     p.bands[b].y, p.bands[b].z, 0, kFs);
      db += DesignDb(d, hz);
    }
    return db;
  };
  double mean = 0.0;
  int n = 0;
  for (int i = 0; i < kMatchBands; ++i) {
    const double hz = MatchBandHz(i);
    if (hz >= kMatchNormLoHz && hz <= kMatchNormHiHz) mean += chain(hz), ++n;
  }
  mean /= n;
  const Error err =
      ErrorOf(DesignMatch(c, 1.0, 100.0, 30.0, 0.0, kFs),
              [&](double hz) { return chain(hz) - mean; });
  CAPTURE(err.rms, err.max);
  REQUIRE(err.rms < 0.3);
  REQUIRE(err.max < 0.6);
}

TEST_CASE("Measurement text parses and normalizes", "[match]") {
  const auto points = ParseMeasurementText(
      "* Measurement data measured by REW\n"
      "Freq(Hz), SPL(dB), Phase(degrees)\n"
      "20, 70.0, 0\n"
      "  100\t76.0\t12\n"
      "1000;80.0\n"
      "20000 , 74.0 , 3\r\n"
      "garbage line\n");
  REQUIRE(points.size() == 4);
  REQUIRE(points[1] == std::pair{100.0, 76.0});
  const std::optional<MatchShape> shape = MatchShapeFromPoints(points);
  REQUIRE(shape);
  double mean = 0.0;
  int n = 0;
  for (int i = 0; i < kMatchBands; ++i) {
    const double hz = MatchBandHz(i);
    if (hz >= kMatchNormLoHz && hz <= kMatchNormHiHz) mean += (*shape)[i], ++n;
  }
  REQUIRE(std::abs(mean / n) < 1e-4);
  // Rising 4 dB from 100 Hz to 1 kHz.
  REQUIRE(std::abs(((*shape)[60] - (*shape)[0]) - 4.0) < 0.1);
  REQUIRE_FALSE(MatchShapeFromPoints({{100.0, 1.0}}));
  REQUIRE_FALSE(MatchShapeFromImpulse(std::vector<float>(100, 0.0f), kFs));
}

TEST_CASE("Match bands run in the engine", "[match]") {
  EngineParams p;
  p.bands[0] = {BandType::kMatch, 1.0, 100.0, 12.0};
  const Stereo x = Noise(24000, 0.5, 3);
  // Without a curve the band passes the input.
  const auto flat = std::make_unique<Engine>();
  flat->SetParams(p);
  flat->Prepare(kFs);
  REQUIRE(MaxAbsDiff(Run(*flat, x), x) < 1e-6);
  // With one, a sine comes out at the curve's gain.
  p.match[0] = Curve(Tilt);
  for (double hz : {100.0, 1000.0, 8000.0}) {
    const Stereo x0 = Sine(24000, hz, 0.1, kFs);
    const auto e = std::make_unique<Engine>();
    e->SetParams(p);
    e->Prepare(kFs);
    const Stereo y = Run(*e, Sine(24000, hz, 0.1, kFs));
    const double gain_db = 20.0 * std::log10(Rms(y, 12000) / Rms(x0, 12000));
    CAPTURE(hz);
    REQUIRE(std::abs(gain_db - Tilt(hz)) < 0.6);
  }
  // A group on Dyn Target Shape at -100% flattens it when it fires.
  p.bands[0].dyn_group = 0;
  p.bands[0].dyn_target = DynTarget::kShape;
  p.bands[0].dyn_range = -100.0;
  p.groups[0].threshold_db = -60.0;
  const auto e = std::make_unique<Engine>();
  e->SetParams(p);
  e->Prepare(kFs);
  const Stereo x0 = Sine(24000, 8000.0, 0.1, kFs);
  const Stereo y = Run(*e, x0);
  REQUIRE(std::abs(20.0 * std::log10(Rms(y, 12000) / Rms(x0, 12000))) <
          0.05);
}

TEST_CASE("Match curves round-trip through preset JSON", "[match]") {
  EngineParams p;
  p.bands[2].type = BandType::kMatch;
  p.match[2] = Curve(SmallSpeaker);
  const EngineParams back = ParseEngineParams(EngineParamsToJson(p));
  REQUIRE(back.match[2].loaded());
  REQUIRE(std::string(back.match[2].name.data()) == "test");
  for (int i = 0; i < kMatchBands; ++i) {
    REQUIRE(std::abs(back.match[2].db[i] - p.match[2].db[i]) <= 0.005f);
    REQUIRE(std::abs(back.match[2].gains[i] - p.match[2].gains[i]) < 0.05f);
  }
  REQUIRE_FALSE(back.match[0].loaded());
  REQUIRE_FALSE(MatchCurveFromJson({{"name", "x"}, {"db", {1, 2}}}));
}

TEST_CASE("Match curves persist in the state, presets and clipboard",
          "[match]") {
  MatchCurves match{};
  match[1] = Curve(SmallSpeaker);
  const ParamValues v = DefaultParamValues();
  // State, with the A/B comparison's own curves.
  AbState ab;
  ab.other = v;
  ab.other_match[4] = Curve(Tilt);
  const std::string s = SerializeState(v, {}, ab, &match);
  MatchCurves back{};
  std::optional<AbState> ab_back;
  REQUIRE(DeserializeState(s, nullptr, &ab_back, &back));
  REQUIRE(back == match);
  REQUIRE(ab_back->other_match == ab.other_match);
  REQUIRE(SerializeState(v, {}, *ab_back, &back) == s);
  // A state without curves clears them.
  REQUIRE(DeserializeState(SerializeState(v), nullptr, nullptr, &back));
  REQUIRE_FALSE(back[1].loaded());

  // User presets.
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "eeq_tests" / "match";
  std::filesystem::remove_all(dir);
  PresetLibrary lib(dir);
  const int index = lib.Save("Speaker", v, nullptr, &match);
  REQUIRE(index >= 0);
  MatchCurves loaded{};
  REQUIRE(lib.Load(index, nullptr, &loaded));
  REQUIRE(loaded == match);

  // Copy and paste carry the curve with the band's shape.
  const BandClip clip = CopyBand(v, 1, &match);
  MatchCurves pasted{};
  ParamValues w = v;
  PasteBand(clip, BandSection::kDynamics, 6, w, &pasted);
  REQUIRE_FALSE(pasted[6].loaded());
  PasteBand(clip, BandSection::kShape, 6, w, &pasted);
  REQUIRE(pasted[6] == match[1]);
}

TEST_CASE("Match files load", "[match]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "eeq_tests" / "match_files";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  // A measurement rising 6 dB from 100 Hz to 10 kHz.
  {
    std::ofstream f(dir / "speaker.txt");
    f << "* REW export\n100 80\n10000 86\n";
  }
  std::string error;
  std::optional<MatchCurve> c = LoadMatchFile(dir / "speaker.txt", &error);
  REQUIRE(c);
  REQUIRE(std::string(c->name.data()) == "speaker");
  REQUIRE(c->db[60] > c->db[0] + 5.5);
  REQUIRE_FALSE(c->inverted);
  // An impulse response: a unit impulse is flat.
  wav::Audio a;
  a.l.assign(4800, 0.0f);
  a.l[0] = 1.0f;
  a.r = a.l;
  wav::Write((dir / "flat.wav").string(), a);
  c = LoadMatchFile(dir / "flat.wav", &error);
  REQUIRE(c);
  for (float db : c->db) REQUIRE(std::abs(db) < 0.01);
  // Junk.
  {
    std::ofstream f(dir / "junk.wav");
    f << "RIFF....WAVEfmt ";
  }
  REQUIRE_FALSE(LoadMatchFile(dir / "junk.wav", &error));
  REQUIRE_FALSE(error.empty());
  REQUIRE_FALSE(LoadMatchFile(dir / "missing.txt", &error));
}

TEST_CASE("A loaded curve inverts and back, and keeps it saved", "[match]") {
  const MatchCurve original = Curve(SmallSpeaker);
  MatchCurve c = original;
  InvertMatchCurve(c);
  REQUIRE(c.inverted);
  REQUIRE(std::string(c.name.data()) == "test");
  for (int i = 0; i < kMatchBands; ++i) REQUIRE(c.db[i] == -original.db[i]);
  REQUIRE_FALSE(c == original);
  const MatchCurve back = *MatchCurveFromJson(MatchCurveToJson(c));
  REQUIRE(back == c);
  REQUIRE_FALSE(MatchCurveToJson(original).contains("inverted"));
  InvertMatchCurve(c);
  REQUIRE(c == original);
}

TEST_CASE("Learning a curve from audio", "[match]") {
  // Noise, and the same noise through a one-pole lowpass at 1 kHz: the
  // learned curve from the noise to the filtered noise is the filter.
  const int n = static_cast<int>(30 * kFs);
  std::vector<float> noise(n), filtered(n);
  uint32_t seed = 1;
  const double a = std::exp(-2.0 * kPi * 1000.0 / kFs);
  double y = 0.0;
  for (int i = 0; i < n; ++i) {
    seed = seed * 1664525u + 1013904223u;
    noise[i] = static_cast<float>(seed / 4294967296.0 - 0.5);
    y = a * y + (1.0 - a) * noise[i];
    filtered[i] = static_cast<float>(y);
  }
  SpectrumAverage reference, source;
  // In uneven pieces, as the UI pops them.
  for (int i = 0; i < n;) {
    const int k = std::min(n - i, 1000 + (i % 3001));
    reference.AddSamples(filtered.data() + i, k);
    source.AddSamples(noise.data() + i, k);
    i += k;
  }
  REQUIRE(source.Seconds(kFs) > 29.0);
  const MatchShape learned =
      MatchDifference(*reference.Shape(kFs), *source.Shape(kFs));
  const MatchShape expected = MatchDifference(
      ShapeOf([&](double hz) {
        const double w = 2.0 * kPi * hz / kFs;
        return 20.0 * std::log10((1.0 - a) /
                                 std::abs(1.0 - a * std::polar(1.0, -w)));
      }),
      MatchShape{});
  for (int i = 0; i < kMatchBands; ++i) {
    const double hz = MatchBandHz(i);
    if (hz < 40.0 || hz > 16000.0) continue;
    INFO(hz << " Hz: " << learned[i] << " vs " << expected[i]);
    REQUIRE(std::abs(learned[i] - expected[i]) < 0.75);
  }

  // Silence doesn't count.
  SpectrumAverage quiet;
  const std::vector<float> zeros(SpectrumAverage::kFftSize * 4, 0.0f);
  quiet.AddSamples(zeros.data(), static_cast<int>(zeros.size()));
  REQUIRE(quiet.Seconds(kFs) == 0.0);
  REQUIRE_FALSE(quiet.Shape(kFs));
}

}  // namespace eeq::test
