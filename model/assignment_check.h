#ifndef ALLSTOPSEQ_MODEL_ASSIGNMENT_CHECK_H_
#define ALLSTOPSEQ_MODEL_ASSIGNMENT_CHECK_H_

#include <optional>
#include <string>

#include "dsp/engine/params.h"
#include "model/param_table.h"

namespace eeq {

// How a band's Dyn assignment fits its band type and its group's Detect
// mode (D25), for the UI to nudge toward what works and call out what
// doesn't.
enum class AssignmentStatus {
  kOk,
  // Works, but probably not as meant: e.g. a Pitch group's Freq at a range
  // that moves the band with the note without tracking it.
  kNote,
  // Does nothing: the band type ignores the target (or its range's sign).
  kNoEffect,
  // Needs another Detect mode: a Vocoder's Shape without a Spectrum group.
  kNeedsDetect,
};

struct AssignmentCheck {
  AssignmentStatus status = AssignmentStatus::kOk;
  std::string message;  // Why, and what would work; empty when kOk.
  bool alert() const {
    return status == AssignmentStatus::kNoEffect ||
           status == AssignmentStatus::kNeedsDetect;
  }
};

// Whether a band type responds to a target at all, from any group.
bool TargetAffects(BandType type, DynTarget target);

// The Dyn Range at which a tracking group's target follows what it tracks
// exactly: a Pitch group's Freq (+8 oct: a band at 27.5 Hz x n sits on
// harmonic n), a Vowel group's Morph on a Vowel band (+4) and a Vowel
// group's Freq (the second formant's span, about +1.4 oct).
std::optional<double> TrackingRange(BandType type, DetectMode detect,
                                    DynTarget target);

// Checks band's Dyn A (slot 0) or Dyn B (slot 1).  An assignment that's off
// is kOk.
AssignmentCheck CheckAssignment(const ParamValues& values, int band, int slot);

// Whether band's Freq tracks a Pitch group exactly (a Freq assignment at
// +8 oct), so its frequency reads as a harmonic of the note: "x2 f0" is
// 55 Hz, sitting on the 2nd harmonic (D25).
bool TracksPitch(const ParamValues& values, int band);

// What Connect sets up for a band joining a group (D25): the target most
// likely wanted for the band type and the group's Detect mode, at a range
// that does something useful (0 for Gain, set by dragging), and for a
// Pitch group's Freq the band's frequency at the fundamental (27.5 Hz,
// harmonic 1).
struct ConnectDefaults {
  DynTarget target = DynTarget::kGain;
  double range = 0.0;  // Physical: dB, octaves, morph steps or %.
  std::optional<double> x;
};
ConnectDefaults DefaultConnection(BandType type, int option,
                                  DetectMode detect);

}  // namespace eeq

#endif  // ALLSTOPSEQ_MODEL_ASSIGNMENT_CHECK_H_
