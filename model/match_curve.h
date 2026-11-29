#ifndef EVERYTHINGEQ_MODEL_MATCH_CURVE_H_
#define EVERYTHINGEQ_MODEL_MATCH_CURVE_H_

#include <filesystem>
#include <complex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dsp/engine/params.h"
#include "model/spectrum_analyzer.h"

namespace eeq {

// Loading a Match band's curve (PLAN.md Phase 2 item 11) from an impulse
// response or a measurement.  Curves are smoothed to 1/6 octave (power
// averaged over each point's 1/6 octave) and normalized to a 0 dB mean over
// kMatchNormLoHz..kMatchNormHiHz.  UI thread: these allocate and take a few
// milliseconds.

inline constexpr double kMatchNormLoHz = 200.0;
inline constexpr double kMatchNormHiHz = 2000.0;

// From (Hz, dB) points in any order and density.  Points are held beyond
// the measured range.  Nullopt with fewer than two usable points.
std::optional<MatchShape> MatchShapeFromPoints(
    std::vector<std::pair<double, double>> points);

// From an impulse response's magnitude.  Nullopt for silence.
std::optional<MatchShape> MatchShapeFromImpulse(const std::vector<float>& ir,
                                                double sample_rate);

// (Hz, dB) pairs from a measurement export (REW, ARC and others): one pair
// per line, separated by spaces, tabs, commas or semicolons, with any
// further columns (phase) ignored.  Lines that don't start with a number
// (headers, comments) are skipped.
std::vector<std::pair<double, double>> ParseMeasurementText(
    std::string_view text);

// Loads a .wav impulse response (mono, or the mid of stereo) or a
// measurement text file.  The curve is named after the file.  Returns
// nullopt and sets *error on failure.
std::optional<MatchCurve> LoadMatchFile(const std::filesystem::path& path,
                                        std::string* error = nullptr);

// Flips a curve (and its inverted flag), turning a measurement into its
// correction and back.
void InvertMatchCurve(MatchCurve& curve);

// The long-term average spectrum of a stream, for learning a Match curve
// from audio (UI thread): Hann-windowed frames of kFftSize, half
// overlapped.  Frames quieter than kSilencePower (mean square) don't count.
class SpectrumAverage {
 public:
  static constexpr int kFftSize = 16384;  // 2.9 Hz bins at 48 kHz.
  static constexpr double kSilencePower = 1e-7;  // -70 dB.

  SpectrumAverage();
  void Clear();
  void AddSamples(const float* samples, int count);
  // Seconds of audio that counted.
  double Seconds(double sample_rate) const {
    return frames_ * (kFftSize / 2) / sample_rate;
  }
  // Smoothed and normalized as a loaded curve is; nullopt before a frame
  // counts.
  std::optional<MatchShape> Shape(double sample_rate) const;

 private:
  Fft fft_;
  std::vector<float> window_;
  std::vector<float> buffer_;  // The next frame, filled up to fill_.
  int fill_ = 0;
  std::vector<std::complex<float>> work_;
  std::vector<double> power_;  // Summed per bin, up to Nyquist.
  int frames_ = 0;
};

// The curve that gives `source` the spectrum of `reference` (both as from
// SpectrumAverage::Shape), normalized as a loaded curve is.
MatchShape MatchDifference(const MatchShape& reference,
                           const MatchShape& source);

}  // namespace eeq

#endif  // EVERYTHINGEQ_MODEL_MATCH_CURVE_H_
