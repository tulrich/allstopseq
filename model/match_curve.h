#ifndef EVERYTHINGEQ_MODEL_MATCH_CURVE_H_
#define EVERYTHINGEQ_MODEL_MATCH_CURVE_H_

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dsp/engine/params.h"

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
// measurement text file.  `invert` flips the curve, turning a measurement
// into its correction.  The curve is named after the file.  Returns
// nullopt and sets *error on failure.
std::optional<MatchCurve> LoadMatchFile(const std::filesystem::path& path,
                                        bool invert,
                                        std::string* error = nullptr);

}  // namespace eeq

#endif  // EVERYTHINGEQ_MODEL_MATCH_CURVE_H_
