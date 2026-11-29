#ifndef EVERYTHINGEQ_PLUGIN_UI_DRAWN_STATE_H_
#define EVERYTHINGEQ_PLUGIN_UI_DRAWN_STATE_H_

namespace eeq {

// What a control last drew from, so it redraws only when that changes (a
// control whose IsDirty() is always true repaints at the full frame rate).
// T is usually a std::tuple of the values Draw reads, quantized to what can
// be seen.
template <typename T>
class DrawnState {
 public:
  // True, keeping `now`, when it differs from the last value kept.
  bool Changed(const T& now) {
    if (kept_ && now == last_) return false;
    last_ = now;
    kept_ = true;
    return true;
  }

 private:
  T last_{};
  bool kept_ = false;
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_PLUGIN_UI_DRAWN_STATE_H_
