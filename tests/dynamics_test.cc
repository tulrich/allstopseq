// Phase 4: dynamics engine (ABOUT.md section 3.B).

#include <catch2/catch_test_macros.hpp>
#include <memory>

#include "dsp/common/math.h"
#include "dsp/dynamics/dynamics_group.h"
#include "model/presets.h"
#include "tests/test_util.h"

namespace eeq::test {

namespace {

constexpr double kFs = 48000.0;
constexpr double kProbeHz =
    8000.0;  // high enough that x^2 ripple through the 1 ms tracker is small

DynamicsGroup MakeGroup(const GroupParams& p) {
  DynamicsGroup g;
  g.SetParams(p);
  g.Prepare(kFs);
  return g;
}

double SineAt(size_t i, double amp) {
  return amp * std::sin(2.0 * kPi * kProbeHz * i / kFs);
}

const EngineParams& FactoryParams(const std::string& name) {
  for (const Preset& p : FactoryPresets()) {
    if (p.name == name) return p.params;
  }
  FAIL("no factory preset " << name);
  static EngineParams none;
  return none;
}

// Output over input level (dB) of the left channels, over the second half.
double LevelChangeDb(const EngineParams& params, const Stereo& in) {
  const auto e = std::make_unique<Engine>();
  e->SetParams(params);
  e->Prepare(kFs);
  const Stereo out = Run(*e, in);
  double pin = 0.0, pout = 0.0;
  for (size_t i = in.size() / 2; i < in.size(); ++i) {
    pin += double(in.l[i]) * in.l[i];
    pout += double(out.l[i]) * out.l[i];
  }
  return 10.0 * std::log10(pout / pin);
}

}  // namespace

TEST_CASE("FastLog2 matches std::log2", "[dynamics]") {
  double worst = 0.0;
  for (double x = 1e-30; x < 1e30; x *= 1.0137) {
    worst = std::max(worst, std::abs(FastLog2(x) - std::log2(x)));
  }
  REQUIRE(worst < 2e-9);
  REQUIRE(FastLog2(1.0) == 0.0);
  REQUIRE(std::abs(FastPowerToDb(0.01) + 20.0) < 1e-9);
}

TEST_CASE("Over: soft knee and modes", "[dynamics]") {
  using G = DynamicsGroup;
  auto near = [](double a, double b) { return std::abs(a - b) < 1e-12; };
  // Hard knee: the distance past the threshold.
  REQUIRE(G::OverDb(-10, -20, 0, TriggerMode::kAbove) == 10.0);
  REQUIRE(G::OverDb(-30, -20, 0, TriggerMode::kAbove) == 0.0);
  REQUIRE(G::OverDb(-30, -20, 0, TriggerMode::kBelow) == 10.0);
  // A 10 dB soft knee bends in from 5 dB before the threshold to 5 dB past.
  REQUIRE(G::OverDb(-25, -20, 10, TriggerMode::kAbove) == 0.0);
  REQUIRE(near(G::OverDb(-20, -20, 10, TriggerMode::kAbove), 1.25));
  REQUIRE(near(G::OverDb(-15, -20, 10, TriggerMode::kAbove), 5.0));
  REQUIRE(near(G::OverDb(-10, -20, 10, TriggerMode::kAbove), 10.0));
  REQUIRE(near(G::OverDb(-22.5, -20, 10, TriggerMode::kBelow),
               7.5 * 7.5 / 20.0));
}

TEST_CASE("Ratio sets a gain target's change, up to its range",
          "[dynamics]") {
  using G = DynamicsGroup;
  GroupParams p;
  p.ratio = 4.0;
  // Above, a cut compresses: 0.75 dB per dB over, stopping at the range.
  REQUIRE(G::GainFraction(p, 8.0, -12.0) == 0.5);
  REQUIRE(G::GainFraction(p, 40.0, -12.0) == 1.0);
  // Above, a boost expands: 3 dB per dB.
  REQUIRE(G::GainFraction(p, 2.0, 12.0) == 0.5);
  // Below, a cut expands (a downward expander) and a boost compresses
  // (upward compression).
  p.mode = TriggerMode::kBelow;
  REQUIRE(G::GainFraction(p, 2.0, -12.0) == 0.5);
  REQUIRE(G::GainFraction(p, 8.0, 12.0) == 0.5);
  // Infinity: a limiter Above, a gate Below.
  p.ratio = kRatioInfinity;
  REQUIRE(G::GainFraction(p, 1e-6, -60.0) == 1.0);
  p.mode = TriggerMode::kAbove;
  REQUIRE(G::GainFraction(p, 6.0, -12.0) == 0.5);
  // 1:1 and a zero range do nothing.
  p.ratio = 1.0;
  REQUIRE(G::GainFraction(p, 20.0, -12.0) == 0.0);
  REQUIRE(G::GainFraction(p, 20.0, 0.0) == 0.0);
}

TEST_CASE("Hysteresis holds the trigger until it falls back", "[dynamics]") {
  using G = DynamicsGroup;
  auto run = [](TriggerMode mode, std::initializer_list<double> levels) {
    bool engaged = false;
    std::vector<double> out;
    for (double db : levels) {
      out.push_back(G::OverDb(db, -20.0, 0.0, mode, 6.0, engaged) > 0.0);
    }
    return out;
  };
  // Above: fires over -20 dB, releases under -26 dB.
  REQUIRE(run(TriggerMode::kAbove, {-22, -18, -22, -25.9, -27, -22}) ==
          std::vector<double>{0, 1, 1, 1, 0, 0});
  // Below: fires under -20 dB, releases over -14 dB.
  REQUIRE(run(TriggerMode::kBelow, {-18, -22, -18, -14.1, -13, -18}) ==
          std::vector<double>{0, 1, 1, 1, 0, 0});
  // Without hysteresis it is the plain over.
  bool engaged = true;
  REQUIRE(G::OverDb(-22, -20, 0, TriggerMode::kAbove, 0.0, engaged) == 0.0);
}

TEST_CASE("Level detection tracks level", "[dynamics]") {
  GroupParams p;
  p.detect = DetectMode::kLevel;
  DynamicsGroup g = MakeGroup(p);
  size_t i = 0;
  for (double amp_db : {-40.0, -12.0, -24.0, -3.0}) {
    const double amp = DbToGain(amp_db);
    double lo = 1e9, hi = -1e9;
    for (size_t n = 0; n < static_cast<size_t>(0.1 * kFs); ++n, ++i) {
      const double s = SineAt(i, amp);
      g.Process(s, s);
      if (n > static_cast<size_t>(0.05 * kFs))
        lo = std::min(lo, g.trigger(0)), hi = std::max(hi, g.trigger(0));
    }
    const double expected = amp_db - 3.0103;  // sine power
    CAPTURE(amp_db, lo, hi);
    REQUIRE(std::abs(0.5 * (lo + hi) - expected) < 0.1);
  }
}

TEST_CASE("Transient detection is level independent", "[dynamics]") {
  GroupParams p;
  p.detect = DetectMode::kTransient;
  p.rms_window_ms = 50.0;

  // Steady sines read ~0 dB of rise at any level.
  for (double amp_db : {-40.0, -6.0}) {
    DynamicsGroup g = MakeGroup(p);
    for (size_t i = 0; i < static_cast<size_t>(kFs); ++i)
      g.Process(SineAt(i, DbToGain(amp_db)), 0.0);
    CAPTURE(amp_db, g.trigger(0));
    REQUIRE(std::abs(g.trigger(0)) < 0.5);
  }

  // Bursts 20 dB above a background give the same peak trigger at any level.
  auto peak_rise = [&](double level_db) {
    DynamicsGroup g = MakeGroup(p);
    double peak = -1e9;
    for (size_t i = 0; i < static_cast<size_t>(kFs); ++i) {
      const bool burst = (i % 12000) < 480;  // 10 ms burst every 250 ms
      const double amp = DbToGain(burst ? level_db : level_db - 20.0);
      g.Process(SineAt(i, amp), 0.0);
      if (i > 12000) peak = std::max(peak, g.trigger(0));
    }
    return peak;
  };
  const double quiet = peak_rise(-40.0), loud = peak_rise(-6.0);
  CAPTURE(quiet, loud);
  REQUIRE(quiet > 6.0);
  REQUIRE(std::abs(quiet - loud) < 1.0);
}

TEST_CASE("Transient detection triggers at the Rise", "[dynamics]") {
  GroupParams p;
  p.threshold_db = -30.0;
  p.rise_db = 10.0;
  REQUIRE(MakeGroup(p).effective_threshold() == -30.0);
  p.detect = DetectMode::kTransient;
  REQUIRE(MakeGroup(p).effective_threshold() == 10.0);
}

TEST_CASE("Attack, hold and release timing", "[dynamics]") {
  GroupParams p;
  p.threshold_db = -20.0;
  p.knee_db = 0.0;
  p.ratio = 61.0;  // Span 1 dB: D is 1 once the tone is 1 dB over.
  p.attack_ms = 10.0;
  p.hold_ms = 20.0;
  p.release_ms = 100.0;
  DynamicsGroup g = MakeGroup(p);

  const size_t on = static_cast<size_t>(0.2 * kFs),
               off = static_cast<size_t>(0.6 * kFs);
  long cross_up = -1, reach63 = -1, cross_down = -1, leave_hold = -1,
       fall63 = -1;
  double held = 0.0;
  for (size_t i = 0; i < static_cast<size_t>(1.2 * kFs); ++i) {
    const double s = (i >= on && i < off) ? SineAt(i, 0.5) : 0.0;
    g.Process(s, s);
    const long n = static_cast<long>(i);
    if (cross_up < 0 && g.trigger(0) > p.threshold_db) cross_up = n;
    if (cross_up >= 0 && reach63 < 0 && g.control(0) >= 1.0 - std::exp(-1.0))
      reach63 = n;
    if (i >= off && cross_down < 0 && g.trigger(0) < p.threshold_db)
      cross_down = n, held = g.control(0);
    if (cross_down >= 0 && leave_hold < 0 && g.control(0) < held)
      leave_hold = n;
    if (leave_hold >= 0 && fall63 < 0 && g.control(0) <= held * std::exp(-1.0))
      fall63 = n;
  }
  const double attack_ms = (reach63 - cross_up) * 1000.0 / kFs;
  const double hold_ms = (leave_hold - cross_down) * 1000.0 / kFs;
  const double release_ms = (fall63 - leave_hold) * 1000.0 / kFs;
  CAPTURE(attack_ms, hold_ms, release_ms);
  REQUIRE(std::abs(attack_ms / p.attack_ms - 1.0) < 0.05);
  REQUIRE(std::abs(hold_ms / p.hold_ms - 1.0) < 0.05);
  REQUIRE(std::abs(release_ms / p.release_ms - 1.0) < 0.05);
}

TEST_CASE("Stereo link", "[dynamics]") {
  GroupParams p;
  p.threshold_db = -30.0;
  p.attack_ms = 1.0;
  for (double link : {0.0, 1.0}) {
    p.link = link;
    DynamicsGroup g = MakeGroup(p);
    for (size_t i = 0; i < static_cast<size_t>(0.1 * kFs); ++i)
      g.Process(SineAt(i, 0.5), 0.0);
    CAPTURE(link);
    REQUIRE(g.control(0) > 0.99);
    REQUIRE(g.control(1) == (link == 1.0 ? g.control(0) : 0.0));
  }
}

TEST_CASE("Feed-forward band-sum detection cannot latch", "[dynamics]") {
  const auto e = std::make_unique<Engine>();
  EngineParams p;
  p.bands[0] = {BandType::kPeak, 1000.0, 12.0, 2.0};
  p.bands[0].dyn_group = 0;
  p.bands[0].dyn_range = 12.0;
  p.groups[0].input = DetectorInput::kInternalBandSum;
  p.groups[0].threshold_db = -30.0;
  p.groups[0].knee_db = 6.0;
  p.groups[0].release_ms = 50.0;
  e->SetParams(p);
  e->Prepare(kFs);

  const size_t len = static_cast<size_t>(60 * kFs);
  Stereo x = Noise(len, 0.25, 12);
  const size_t silence_from = len - static_cast<size_t>(kFs);
  for (size_t i = silence_from; i < len; ++i) x.l[i] = x.r[i] = 0.0f;
  const Stereo y = Run(*e, x);
  REQUIRE(AllFinite(y));
  REQUIRE(MaxAbs(y) < 0.25 * DbToGain(24.0));
  REQUIRE(e->group(0).control(0) < 1e-3);  // released after the input stops
}

TEST_CASE("Resonant touch-wah sweep stress", "[dynamics]") {
  // Peak +12 dB, Q 6, frequency driven 20 Hz -> 0.45 fs by a 0/1 square-wave D.
  const auto e = std::make_unique<Engine>();
  EngineParams p;
  p.bands[0] = {BandType::kPeak, 20.0, 12.0, 6.0};
  p.bands[0].dyn_group = 0;
  p.bands[0].dyn_target = DynTarget::kFreq;
  p.bands[0].dyn_range = std::log2(0.45 * kFs / 20.0);
  GroupParams& g = p.groups[0];
  g.input = DetectorInput::kExternalSc;
  g.threshold_db = -20.0;
  g.attack_ms = 0.5;
  g.release_ms = 0.5;
  e->SetParams(p);
  e->Prepare(kFs);

  const size_t len = static_cast<size_t>(5 * kFs);
  const Stereo x = Noise(len, 0.5, 13);
  Stereo sc(len);
  for (size_t i = 0; i < len; ++i)
    sc.l[i] = sc.r[i] =
        (i / 2400) % 2 ? static_cast<float>(SineAt(i, 0.5)) : 0.0f;
  const Stereo y = Run(*e, x, &sc);
  REQUIRE(AllFinite(y));
  CAPTURE(MaxAbs(y));
  REQUIRE(MaxAbs(y) < 0.5 * DbToGain(12.0) * 2.0);
}

TEST_CASE("Vowel morph target sweeps the formants", "[dynamics]") {
  const auto e = std::make_unique<Engine>();
  EngineParams p;
  p.bands[0] = {BandType::kVowel, 0.0, 12.0, 1.0};
  p.bands[0].dyn_group = 0;
  p.bands[0].dyn_target = DynTarget::kMorph;
  p.bands[0].dyn_range = 4.0;
  p.groups[0].input = DetectorInput::kExternalSc;
  p.groups[0].threshold_db = -20.0;
  p.groups[0].ratio = 11.0;  // Span 6 dB: full sweep 6 dB over; the tone is 11 dB over.
  p.groups[0].attack_ms = 1.0;
  e->SetParams(p);
  e->Prepare(kFs);
  const size_t len = static_cast<size_t>(0.2 * kFs);
  Stereo sc(len);
  for (size_t i = 0; i < len; ++i)
    sc.l[i] = sc.r[i] = static_cast<float>(SineAt(i, 0.5));
  Run(*e, Stereo(len), &sc);
  // Fully triggered: morph 0 + 4 = /i/, so F2 sits at ~2290 Hz.
  const double f2 = std::atan(e->band(0).design(0).cells[1].g) * kFs / kPi;
  CAPTURE(f2);
  REQUIRE(std::abs(f2 / 2290.0 - 1.0) < 0.01);
}

TEST_CASE("Noise Gate preset closes on quiet audio and opens on loud",
          "[dynamics]") {
  const EngineParams& gate = FactoryParams("Noise Gate");
  const auto n = static_cast<size_t>(kFs);
  // Quiet audio is silenced; a loud tone passes.
  REQUIRE(LevelChangeDb(gate, Sine(n, 1000.0, 0.001, kFs)) < -100.0);
  REQUIRE(LevelChangeDb(gate, Sine(n, 30.0, 0.001, kFs)) < -100.0);
  REQUIRE(std::abs(LevelChangeDb(gate, Sine(n, 200.0, 0.3, kFs))) < 0.5);
}

TEST_CASE("Noise Gate preset stays open just under its threshold",
          "[dynamics]") {
  const EngineParams& gate = FactoryParams("Noise Gate");
  // A 1 kHz tone at -48 dB RMS: between the -45 dB threshold and the -51 dB
  // release point.
  const double amp = std::pow(10.0, -48.0 / 20.0) * std::sqrt(2.0);
  const auto n = static_cast<size_t>(kFs);
  const Stereo quiet = Sine(n, 1000.0, amp, kFs);
  // Alone, it never opens the gate ...
  REQUIRE(LevelChangeDb(gate, quiet) < -100.0);
  // ... but after a loud start the gate stays open through it.
  Stereo burst = quiet;
  for (size_t i = 0; i < n / 4; ++i) burst.l[i] = burst.r[i] *= 50.f;
  REQUIRE(std::abs(LevelChangeDb(gate, burst)) < 0.5);
}

TEST_CASE("De-Esser preset cuts loud sibilance only", "[dynamics]") {
  const EngineParams& de_esser = FactoryParams("De-Esser");
  const auto n = static_cast<size_t>(0.5 * kFs);
  const double ess = LevelChangeDb(de_esser, Sine(n, 7000.0, 0.3, kFs));
  REQUIRE(ess < -6.0);
  REQUIRE(ess > -10.5);
  // Quiet highs and the body of the voice pass.
  REQUIRE(std::abs(LevelChangeDb(de_esser, Sine(n, 7000.0, 0.003, kFs))) < 0.5);
  REQUIRE(std::abs(LevelChangeDb(de_esser, Sine(n, 300.0, 0.3, kFs))) < 0.3);
}

TEST_CASE("Compressor presets compress by their ratios", "[dynamics]") {
  // Output level for a steady 8 kHz tone at `rms_db` (dBFS RMS).
  auto out_db = [](const EngineParams& p, double rms_db) {
    const double amp = std::pow(10.0, rms_db / 20.0) * std::sqrt(2.0);
    const auto n = static_cast<size_t>(0.5 * kFs);
    return rms_db + LevelChangeDb(p, Sine(n, kProbeHz, amp, kFs));
  };
  struct Case {
    const char* name;
    double lo_db, hi_db;  // Past the knee, within the bands' Dyn Range.
    double ratio;         // Negative: expansion (1:-ratio).
  };
  const Case cases[] = {
      {"VCA Bus Compressor", -16.0, -4.0, 4.0},
      {"FET Vocal Compressor", -24.0, -8.0, 4.0},
      {"FET All-Buttons", -28.0, -5.0, 20.0},
      {"Opto Leveler", -18.0, -4.0, 3.0},  // Two groups at 1.5:1.
      {"Vari-Mu Glue", -14.0, -4.0, 2.0},
      {"Upward Compressor", -40.0, -22.0, 2.0},
      {"Downward Expander", -53.0, -39.0, -2.0},
      {"Sidechain Pump (SC)", -40.0, -30.0, 1.0},  // Keyed: no sidechain.
  };
  for (const Case& c : cases) {
    CAPTURE(c.name, c.lo_db, c.hi_db);
    const EngineParams& p = FactoryParams(c.name);
    const double slope = (out_db(p, c.hi_db) - out_db(p, c.lo_db)) /
                         (c.hi_db - c.lo_db);
    const double expected = c.ratio > 0.0 ? 1.0 / c.ratio : -c.ratio;
    REQUIRE(std::abs(slope - expected) < 0.03);
  }
  // The limiter holds the level at -1 dBFS RMS (6 dB of gain, threshold
  // -7 dB, infinite ratio).
  const EngineParams& limiter = FactoryParams("Peak Limiter (+6 dB)");
  REQUIRE(std::abs(out_db(limiter, -6.0) + 1.0) < 0.5);
  REQUIRE(std::abs(out_db(limiter, 4.0) + 1.0) < 0.5);
  REQUIRE(std::abs(out_db(limiter, -20.0) - -14.0) < 0.1);  // +6 dB under.
}

TEST_CASE("Multiband Bus Compressor compresses each region on its own",
          "[dynamics]") {
  const EngineParams& p = FactoryParams("Multiband Bus Compressor");
  const auto n = static_cast<size_t>(kFs);
  auto change = [&](double hz, double rms_db) {
    const double amp = std::pow(10.0, rms_db / 20.0) * std::sqrt(2.0);
    return LevelChangeDb(p, Sine(n, hz, amp, kFs));
  };
  for (double hz : {60.0, 1000.0, 10000.0}) {
    CAPTURE(hz);
    REQUIRE(std::abs(change(hz, -45.0)) < 0.3);  // Quiet passes.
    REQUIRE(change(hz, -6.0) < -3.0);            // Loud is turned down.
  }
  // A loud low tone leaves the top end alone.
  Stereo mix = Sine(n, 60.0, 0.7, kFs);
  const Stereo top = Sine(n, 10000.0, 0.003, kFs);
  for (size_t i = 0; i < n; ++i) mix.l[i] += top.l[i], mix.r[i] += top.r[i];
  const auto e = std::make_unique<Engine>();
  e->SetParams(p);
  e->Prepare(kFs);
  Run(*e, mix);
  // As applied: band 2 follows G1 and band 7 G3 (Gain targets).
  CAPTURE(e->band_control(1, 0), e->band_control(6, 0));
  REQUIRE(e->band_control(1, 0) > 0.5);
  REQUIRE(e->band_control(6, 0) < 0.01);
}

TEST_CASE("Bypassing a compressing band passes the audio unchanged",
          "[dynamics]") {
  // A compressor's band, bypassed while it's pulling the level down, stops
  // affecting the audio (its dynamics don't linger).
  EngineParams p = FactoryParams("VCA Bus Compressor");
  const auto e = std::make_unique<Engine>();
  e->SetParams(p);
  e->Prepare(kFs);
  const auto n = static_cast<size_t>(kFs);
  const Stereo loud = Sine(n, 1000.0, 0.7, kFs);
  auto change_db = [](const Stereo& in, const Stereo& out) {
    double pin = 0.0, pout = 0.0;
    for (size_t i = in.size() / 2; i < in.size(); ++i) {
      pin += double(in.l[i]) * in.l[i];
      pout += double(out.l[i]) * out.l[i];
    }
    return 10.0 * std::log10(pout / pin);
  };
  const double compressed = change_db(loud, Run(*e, loud));
  CAPTURE(compressed);
  REQUIRE(compressed < -2.0);
  p.bands[4].bypass = true;
  e->SetParams(p);
  e->TakeGroupActivity(0);  // Clears what it showed while compressing.
  const double bypassed = change_db(loud, Run(*e, loud));
  CAPTURE(bypassed);
  REQUIRE(std::abs(bypassed) < 0.05);
  // Nor is it shown as applying anything.
  REQUIRE(e->band_control(4, 0) == 0.0);
  REQUIRE(e->TakeGroupActivity(0) == 0.0);
}

}  // namespace eeq::test
