#ifndef ALLSTOPSEQ_DSP_BANDS_VOWEL_H_
#define ALLSTOPSEQ_DSP_BANDS_VOWEL_H_

#include <array>

namespace eeq {

inline constexpr double kVowelMorphMax = 4.0;
inline constexpr double kTractScaleMin = 0.70;
inline constexpr double kTractScaleMax = 1.40;
inline constexpr std::array<double, 3> kFormantQ = {5.0, 8.0, 10.0};

struct Formants {
  std::array<double, 3> hz;
  std::array<double, 3> weight_db;  // natural relative weights
};

// Interpolate the vowel table (OO, OH, AH, EH, EE at 0..4).  Frequencies are
// interpolated in log space, weights in dB.
Formants VowelFormants(double morph);

// A Vowel group's control for a Freq target (D25): the sung vowel's second
// formant, as a fraction of its range OO..EE in octaves, so a band with
// Dyn Range +VowelF2Octaves() follows the formant (at OO it stays put).
// `fraction` is the group's D, morph / kVowelMorphMax.
double VowelF2Octaves();
double VowelF2Control(double fraction);

}  // namespace eeq

#endif  // ALLSTOPSEQ_DSP_BANDS_VOWEL_H_
