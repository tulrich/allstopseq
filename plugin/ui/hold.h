#ifndef ALLSTOPSEQ_PLUGIN_UI_HOLD_H_
#define ALLSTOPSEQ_PLUGIN_UI_HOLD_H_

#include <algorithm>
#include <chrono>
#include <cmath>

namespace eeq {

// Press and hold: a press that stays put for a moment before it's released,
// the touch screen's right-click (ABOUT.md section 4).  Works the same with a
// mouse.  Begin on mouse down, Move on drag, and End on mouse up says whether
// the press was a hold.
class HoldGesture {
 public:
  static constexpr double kSeconds = 0.45;
  static constexpr float kSlop = 6.f;  // Movement that still counts as still.

  void Begin(float x, float y) {
    active_ = true;
    moved_ = false;
    x_ = x;
    y_ = y;
    start_ = Clock::now();
  }
  void Move(float x, float y) {
    if (std::hypot(x - x_, y - y_) > kSlop) moved_ = true;
  }
  bool End() {
    const bool held =
        active_ && !moved_ &&
        std::chrono::duration<double>(Clock::now() - start_).count() >=
            kSeconds;
    active_ = false;
    return held;
  }
  void Cancel() { active_ = false; }
  bool active() const { return active_; }
  float x() const { return x_; }
  float y() const { return y_; }

 private:
  using Clock = std::chrono::steady_clock;
  bool active_ = false;
  bool moved_ = false;
  float x_ = 0.f, y_ = 0.f;
  Clock::time_point start_;
};

// The drag gear for touch-style fine adjustment: moving the pointer away
// from where a drag began, across the drag's direction, slows it (1 within
// kNear, down to 0.1 far away), like scrubbing on iOS.
inline double ScrubGear(float away) {
  constexpr float kNear = 24.f, kPerHalving = 48.f;
  const float beyond = std::max(0.f, std::abs(away) - kNear);
  return std::max(0.1, 1.0 / (1.0 + beyond / kPerHalving));
}

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_UI_HOLD_H_
