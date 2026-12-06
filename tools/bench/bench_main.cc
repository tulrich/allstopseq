// CPU benchmark: runs the engine over generated audio for every factory
// preset and a synthetic worst case, and prints the cost as a percentage of
// one core in real time (Phase 8 budget: 2% of an Apple M1 core).
//
//   bench [--block N] [--rate HZ] [--seconds S] [--filter SUBSTRING]
//         [--runs R]
//
// Each case renders `seconds` of audio in blocks of N samples, R times
// (default 3); the fastest run counts.  Many runs make a case long enough to
// profile.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "dsp/engine/engine.h"
#include "model/presets.h"
#include "tools/render/signals.h"

namespace eeq {
namespace {

struct Case {
  std::string name;
  EngineParams params;
};

// Every band dynamic (designs recomputed every control sub-block), four
// band-sum groups with K-weighted sidechains, 5 ms lookahead.
EngineParams WorstCase() {
  EngineParams p;
  const BandType types[kNumBands] = {
      BandType::kHp,        BandType::kVintageLow, BandType::kPeak,
      BandType::kBandShelf, BandType::kVowel,      BandType::kFletcherMunson,
      BandType::kVintageHigh, BandType::kLp};
  for (int b = 0; b < kNumBands; ++b) {
    BandParams& bp = p.bands[b];
    bp.type = types[b];
    bp.x = 60.0 * std::pow(2.0, b * 1.2);
    bp.y = 4.0;
    bp.z = 1.0;
    if (bp.type == BandType::kHp || bp.type == BandType::kLp) {
      bp.x = bp.type == BandType::kHp ? 40.0 : 16000.0;
      bp.z = 0.7071;
      bp.option = static_cast<int>(FilterSlope::k48);
    }
    if (bp.type == BandType::kPeak) {
      bp.option = static_cast<int>(PeakQ::kProportional);
    }
    if (bp.type == BandType::kVowel) bp.x = 2.0, bp.z = 1.0;
    if (bp.type == BandType::kBandShelf) bp.z = 2.0;
    if (bp.type == BandType::kFletcherMunson) bp.y = 10.0;
    if (bp.type == BandType::kVintageLow || bp.type == BandType::kVintageHigh)
      bp.z = 3.0;
    bp.dyn_group = b % kNumGroups;
    bp.dyn_target = bp.type == BandType::kHp || bp.type == BandType::kLp
                        ? DynTarget::kFreq
                        : DynTarget::kGain;
    bp.dyn_range = bp.dyn_target == DynTarget::kFreq ? 1.0 : -6.0;
    bp.dyn_b_group = (b + 1) % kNumGroups;
    bp.dyn_b_target = bp.type == BandType::kVowel ? DynTarget::kMorph
                                                  : DynTarget::kFreq;
    bp.dyn_b_range = 0.5;
  }
  for (GroupParams& g : p.groups) {
    g.input = DetectorInput::kInternalBandSum;
    g.sc_filter = ScFilter::kKWeight;
    g.threshold_db = -30.0;
    g.knee_db = 12.0;
    g.attack_ms = 2.0;
    g.release_ms = 80.0;
  }
  p.global.lookahead_ms = 5.0;
  return p;
}

// Seconds to render `seconds` of audio, fastest of `runs`.
double Time(const EngineParams& params, const wav::Audio& in,
            const wav::Audio& sc, double fs, int block, int runs) {
  double best = 1e30;
  std::vector<float> out_l(in.l.size()), out_r(in.l.size());
  for (int run = 0; run < runs; ++run) {
    const auto engine = std::make_unique<Engine>();
    engine->set_run_idle_groups(false);  // As with the editor closed.
    engine->SetParams(params);
    engine->Prepare(fs);
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t pos = 0; pos + block <= in.l.size(); pos += block) {
      const float* ip[2] = {in.l.data() + pos, in.r.data() + pos};
      const float* sp[2] = {sc.l.data() + pos, sc.r.data() + pos};
      float* op[2] = {out_l.data() + pos, out_r.data() + pos};
      engine->Process(ip, sp, op, block);
    }
    const auto t1 = std::chrono::steady_clock::now();
    best = std::min(best, std::chrono::duration<double>(t1 - t0).count());
  }
  return best;
}

int Main(int argc, char** argv) {
  int block = 64, runs = 3;
  double fs = 48000.0, seconds = 10.0;
  std::string filter;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string a = argv[i];
    if (a == "--block") block = std::atoi(argv[i + 1]);
    else if (a == "--rate") fs = std::atof(argv[i + 1]);
    else if (a == "--seconds") seconds = std::atof(argv[i + 1]);
    else if (a == "--filter") filter = argv[i + 1];
    else if (a == "--runs") runs = std::max(1, std::atoi(argv[i + 1]));
    else {
      std::fprintf(stderr, "unknown argument %s\n", a.c_str());
      return 2;
    }
  }

  // A vocal on the left and keys on the right; drums in the sidechain.
  wav::Audio in = signals::Generate("vocal", fs, seconds, 1, 100.0);
  in.r = signals::Generate("keys", fs, seconds, 2, 100.0).l;
  const wav::Audio sc = signals::Generate("snare", fs, seconds, 3, 100.0);

  std::vector<Case> cases;
  cases.push_back({"(worst case)", WorstCase()});
  for (const Preset& p : FactoryPresets()) cases.push_back({p.name, p.params});

  std::printf("%-32s %8s %10s\n", "case", "% core", "us/block");
  for (const Case& c : cases) {
    if (!filter.empty() && c.name.find(filter) == std::string::npos) continue;
    const double t = Time(c.params, in, sc, fs, block, runs);
    const double audio = static_cast<double>(in.l.size() / block * block) / fs;
    std::printf("%-32s %8.3f %10.2f\n", c.name.c_str(), 100.0 * t / audio,
                1e6 * t / (audio * fs / block));
  }
  return 0;
}

}  // namespace
}  // namespace eeq

int main(int argc, char** argv) { return eeq::Main(argc, argv); }
