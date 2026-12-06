#ifndef ALLSTOPSEQ_MODEL_RESPONSE_CURVES_H_
#define ALLSTOPSEQ_MODEL_RESPONSE_CURVES_H_

#include <array>
#include <complex>
#include <vector>

#include "dsp/bands/vocoder.h"
#include "dsp/engine/params.h"

namespace eeq {

// Magnitude responses for the EQ graph, computed analytically from the same
// coefficient designs the audio uses (PLAN.md, "One source of truth for
// curves").

// `count` log-spaced frequencies from lo to hi.
std::vector<double> DisplayFrequencies(int count, double lo = 20.0,
                                       double hi = 20000.0);

// Per-group dynamics control values D in [0, 1] (0 = static settings).
using GroupControls = std::array<double, kNumGroups>;
// What the engine last applied to a band (Engine::band_control and
// vocoder_shape): its Dyn A and Dyn B control values (a Spectrum group's
// are the band's own readings) and a Vocoder's shape.
struct BandLive {
  std::array<double, 2> control{};
  VocoderShape shape{};
  bool operator==(const BandLive&) const = default;
};
using LiveBands = std::array<BandLive, kNumBands>;

struct ChainResponse {
  // Magnitude in dB of each band's own output (empty for Off bands).
  // With a Comb in the chain, every curve is power-averaged over each
  // display point's share of the axis, so teeth denser than the points show
  // their average effect.
  // Bypassed bands still get a curve; they are left out of `total_db`.
  std::array<std::vector<float>, kNumBands> band_db;
  // The whole chain (what Normal output mode plays; in the split modes, the
  // split side plus the residual), excluding Output Gain.  Per-band Chan
  // routing is not modeled: every band is drawn as if it processed both
  // channels.
  std::vector<float> total_db;
  // In the split output modes (else empty): what bands 1..kSplitBands pick,
  // and the residual after the other bands.
  std::vector<float> split_db, residual_db;
};

// Response of one band's main output (and its crossover complement) with
// dynamics control values applied for its Dyn A and Dyn B assignments.
std::complex<double> BandParamsResponse(const BandParams& bp, double control_a,
                                        double control_b, double global_scale,
                                        double freq_hz, double sample_rate,
                                        std::complex<double>* complement);

// With `live`, each band uses its own applied controls and shape instead
// of `controls`.
void ComputeChainResponse(const EngineParams& params,
                          const GroupControls& controls, double sample_rate,
                          const std::vector<double>& freqs, ChainResponse& out,
                          const LiveBands* live = nullptr);

}  // namespace eeq

#endif  // ALLSTOPSEQ_MODEL_RESPONSE_CURVES_H_
