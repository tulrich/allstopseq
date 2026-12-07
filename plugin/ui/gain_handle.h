#ifndef ALLSTOPSEQ_PLUGIN_UI_GAIN_HANDLE_H_
#define ALLSTOPSEQ_PLUGIN_UI_GAIN_HANDLE_H_

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "IControl.h"
#include "model/slot_mapping.h"
#include "plugin/ui/hold.h"
#include "plugin/ui/theme.h"

namespace eeq {

// Output Gain as a tab on the EQ graph's right edge, at the gain's level on
// the graph's dB scale, so it sits where the curve's flat parts are drawn
// (the graph raises its responses by the Output Gain).  Drag it vertically
// (Shift, or moving left into the graph, = fine); double-click or
// Option-click for 0 dB.  Its readout shows
// beside it while the gain isn't 0 dB or the tab is hovered.
//
// The control covers a strip of the graph wide enough for the readout, but
// only its right edge takes the mouse, so the graph keeps the rest.
class GainHandle final : public iplug::igraphics::IControl {
 public:
  static constexpr float kWidth = 64.f;  // Drawn strip, readout included.

  GainHandle(const iplug::igraphics::IRECT& bounds, int param_id,
             double range_db)
      : IControl(bounds, param_id), range_db_(range_db) {}

  void OnResize() override {
    mTargetRECT = mRECT.GetFromRight(kHitWidth);
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const iplug::IParam* p = GetParam();
    if (!p) return;
    const bool active = mMouseIsOver || dragging_;
    const float y = YForDb(p->Value());
    const ig::IRECT tab(mRECT.R - kTabWidth, y - kTabHalfH, mRECT.R,
                        y + kTabHalfH);
    g.FillRoundRect(active ? theme::kText : theme::kTextDim, tab, 2.f);
    for (const float dy : {-3.f, 0.f, 3.f}) {
      g.DrawLine(theme::kBackground, tab.L + 2.f, y + dy, tab.R - 2.f,
                 y + dy);
    }
    if (active || std::abs(p->Value()) > 1e-9) {
      char buf[16];
      std::snprintf(buf, sizeof(buf), "%+.*f dB", kLevelDecimals, p->Value());
      const ig::IRECT readout(tab.L - 3.f - kReadoutWidth, y - 8.f,
                              tab.L - 3.f, y + 8.f);
      g.FillRoundRect(ig::IColor(220, 30, 30, 34), readout, 2.f);
      g.DrawText(theme::Text(theme::kSmall, theme::kText, ig::EAlign::Center),
                 buf, readout);
    }
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    if (mod.A) {
      SetValueToDefault();
      return;
    }
    dragging_ = true;
    down_x_ = x;
    raw_ = GetParam() ? GetParam()->GetNormalized() : GetValue();
    SetDirty(false);
  }

  void OnMouseDrag(float x, float y, float dx, float dy,
                   const iplug::igraphics::IMouseMod& mod) override {
    const iplug::IParam* p = GetParam();
    if (!p) return;
    // Track the graph's scale: a pixel is the same dB as on the curve.  The
    // plugin snaps to detents; accumulate unsnapped so small moves add up.
    const double db_per_px = range_db_ / (0.5 * mRECT.H());
    const double span = p->GetMax() - p->GetMin();
    // Shift, or moving left into the graph, is fine.
    const double gear = mod.S ? 0.1 : ScrubGear(x - down_x_);
    raw_ = std::clamp(raw_ - dy * db_per_px / span * gear, 0.0, 1.0);
    SetValue(raw_);
    SetDirty(true);
  }

  void OnMouseUp(float x, float y,
                 const iplug::igraphics::IMouseMod& mod) override {
    dragging_ = false;
    SetDirty(false);
  }

  void OnMouseDblClick(float x, float y,
                       const iplug::igraphics::IMouseMod& mod) override {
    // Outside a mouse-down gesture, so make it one.
    iplug::IEditorDelegate* delegate = GetDelegate();
    delegate->BeginInformHostOfParamChangeFromUI(GetParamIdx());
    SetValueToDefault();
    delegate->EndInformHostOfParamChangeFromUI(GetParamIdx());
  }

 private:
  static constexpr float kHitWidth = 24.f;  // Touch-sized.
  static constexpr float kTabWidth = 10.f;
  static constexpr float kTabHalfH = 8.f;
  static constexpr float kReadoutWidth = 50.f;

  // The graph's dB scale (EqGraph::GridY), with the tab kept inside.
  float YForDb(double db) const {
    const float y = mRECT.MH() - static_cast<float>(db / range_db_) * 0.5f *
                                     mRECT.H();
    return std::clamp(y, mRECT.T + kTabHalfH, mRECT.B - kTabHalfH);
  }

  double range_db_;
  double raw_ = 0.0;
  float down_x_ = 0.f;
  bool dragging_ = false;
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_UI_GAIN_HANDLE_H_
