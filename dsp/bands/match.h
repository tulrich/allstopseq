#ifndef EVERYTHINGEQ_DSP_BANDS_MATCH_H_
#define EVERYTHINGEQ_DSP_BANDS_MATCH_H_

#include <array>

#include "dsp/bands/band_design.h"
#include "dsp/engine/params.h"

namespace eeq {

// Match band (PLAN.md Phase 2 item 11): a loaded frequency response
// (MatchCurve, smoothed to 1/6 octave) imposed by a bank of kMatchBands bells
// 1/6 octave apart and 1/3 octave wide.  FitMatch finds the bell gains once,
// when a curve is loaded; the band scales them by its Amount, moves the bank
// by its Shift and clamps boosts at its Max Boost.  The curve is mono: one
// design serves both channels.

// The bank's bell centers (and the curve's points), kMatchLoHz up.
double MatchBandHz(int i);
inline constexpr double kMatchBellOctaves = 2.0 * kMatchSpacingOct;
// A curve's points stay within +-kMatchMaxDb.
inline constexpr double kMatchMaxDb = 60.0;

// The bell gains (dB, within +-kMaxGainDb) whose analog responses sum to
// `db` (least squares over the band centers and points between them).
// Takes a few milliseconds: call it off the audio thread.
MatchShape FitMatch(const MatchShape& db);

// Builds the static tables MatchDesigner uses (allocates once).
void PrepareMatchTables();

// Sets the curve's name (truncated) and target (rounded to 0.01 dB), and
// fits its gains.
void SetMatchCurve(MatchCurve& curve, const char* name, const MatchShape& db);

// Designs the bank, caching what depends only on the shift so that a moving
// amount costs little.  Max Boost clips the scaled target, and the clipped
// excess comes off the gains through the linearized fit.  Bells below a
// sixth of the sample rate are bilinear (Q prewarped), the rest
// analog-matched; bells shifted above 0.45 x the sample rate are flat.
// Doesn't allocate after PrepareMatchTables().
class MatchDesigner {
 public:
  void Prepare(double sample_rate);
  // Designs `curve` at `shift` (ratio), `amount` (%) and `max_boost_db`,
  // with `level_db` of broadband gain.  Returns false (and leaves design()
  // alone) when nothing changed since the last call.
  bool Update(const MatchCurve& curve, double shift, double amount,
              double max_boost_db, double level_db);
  const BandDesign& design() const { return design_; }

 private:
  double fs_ = 48000.0;
  bool valid_ = false;
  double shift_ = 0.0, level_db_ = 0.0, amount_ = 0.0, max_boost_db_ = 0.0;
  MatchShape source_{};  // The curve's gains, as last designed.
  std::array<double, kMatchBands> hz_{}, g_{}, qw_{}, target_{};
  std::array<float, kMatchBands> applied_{};  // Gain per bell, dB.
  BandDesign design_;
};

// The design for one set of parameters (for the graph).
BandDesign DesignMatch(const MatchCurve& curve, double shift, double amount,
                       double max_boost_db, double level_db,
                       double sample_rate);

}  // namespace eeq

#endif  // EVERYTHINGEQ_DSP_BANDS_MATCH_H_
