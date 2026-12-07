#ifndef ALLSTOPSEQ_PLUGIN_UI_BAND_RIBBON_H_
#define ALLSTOPSEQ_PLUGIN_UI_BAND_RIBBON_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "IControl.h"
#include "plugin/ui/hold.h"
#include "model/response_curves.h"
#include "model/slot_mapping.h"
#include "plugin/ui/drawn_state.h"
#include "plugin/ui/editor_model.h"
#include "plugin/ui/theme.h"

namespace eeq {

// The band ribbon over the graph (ABOUT.md section 4): one cell per band
// slot showing its color and a large icon of its type's curve; click to
// select, click the selected band for its type menu.  The dot at the right
// of each cell toggles the band's bypass (when shown).  Off bands show a
// dash, bypassed bands are dimmed and struck through.
//
// Shift-click selects a range of bands and Command-click adds or removes
// one; the selection is where pastes land and what a power dot toggles.
// Right-click (or Control-click) a band for Copy, Paste and the rest.
class BandRibbon final : public iplug::igraphics::IControl {
 public:
  struct Actions {
    std::function<void(int)> copy;  // Copy this band.
    std::function<bool()> can_paste;
    // Paste a section (BandSection) onto these bands.
    std::function<void(int, const std::vector<int>&)> paste;
  };

  BandRibbon(const iplug::igraphics::IRECT& bounds, EditorModel& model,
             Actions actions)
      : IControl(bounds),
        model_(model),
        actions_(std::move(actions)),
        menu_(""),
        context_menu_("") {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
    SetTooltip(
        "Bands: click to select, click the selected band to change its type. "
        "Shift-click selects a range, Command-click adds a band; right-click "
        "for Copy and Paste. The dot turns a band on or off (bypass).");
  }

  // The selected bands, in order (the edited band and any added to it).
  std::vector<int> Selection() const {
    std::vector<int> bands;
    const int primary = model_.SelectedBand();
    for (int b = 0; b < kNumBands; ++b) {
      if (b == primary || extra_[b]) bands.push_back(b);
    }
    return bands;
  }
  void SelectAll() {
    extra_.fill(true);
    SetDirty(false);
  }

  void SetShowPower(bool show) { show_power_ = show; }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const ParamValues v = model_.Values();
    const int selected = model_.SelectedBand();
    for (int b = 0; b < kNumBands; ++b) {
      const ig::IRECT cell = Cell(b);
      const int type =
          static_cast<int>(std::lround(v[BandParamId(b, BandField::kType)]));
      const bool bypassed = v[BandParamId(b, BandField::kBypass)] >= 0.5;
      const bool is_selected = b == selected;
      const bool in_selection = is_selected || extra_[b];
      g.FillRoundRect(in_selection ? theme::kPanelRaised : theme::kPanel, cell,
                      3.f);
      g.DrawRoundRect(is_selected    ? theme::kAccent
                      : in_selection ? theme::kAccent.WithOpacity(0.5f)
                                     : theme::kBorder,
                      cell, 3.f, nullptr, in_selection ? 1.5f : 1.f);
      const ig::IColor color = theme::BandColor(b);
      const float a = bypassed ? 0.35f : 1.f;
      g.FillRect(color.WithOpacity(a), cell.GetFromLeft(4.f).GetVPadded(-4.f));
      ig::IRECT content = cell.GetReducedFromLeft(7.f);
      if (show_power_) {
        const ig::IRECT power = PowerRect(b);
        content.R = power.L - 2.f;
        if (hover_power_ == b) {
          g.FillRoundRect(theme::kText.WithOpacity(0.1f), power, 3.f);
        }
        g.DrawLine(theme::kGrid, power.L, power.T + 3.f, power.L,
                   power.B - 3.f);
        const float cx = power.MW(), cy = power.MH();
        if (!bypassed) g.FillCircle(color, cx, cy, 5.f);
        g.DrawCircle(bypassed ? theme::kTextDim : color, cx, cy, 4.f, nullptr,
                     2.f);
      }
      // The type's curve, as large as the cell allows.
      const ig::IRECT icon = content.GetPadded(-4.f, -5.f, -4.f, -5.f);
      DrawIcon(g, static_cast<BandType>(type), icon, color.WithOpacity(a),
               1.75f);
      if (bypassed) {
        g.DrawLine(theme::kTextDim, content.L + 2.f, content.B - 5.f,
                   content.R - 2.f, content.T + 5.f);
      }
    }
    // In the split output modes, a bar between the split side and the
    // bands that shape the residual.
    if (static_cast<OutputMode>(
            std::lround(v[GlobalParamId(GlobalField::kOutputMode)])) !=
        OutputMode::kNormal) {
      const float x = 0.5f * (Cell(kSplitBands - 1).R + Cell(kSplitBands).L);
      g.DrawLine(theme::kGain, x, mRECT.T, x, mRECT.B, nullptr, 2.f);
    }
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    for (int b = 0; b < kNumBands; ++b) {
      if (!Cell(b).Contains(x, y)) continue;
      const ParamValues v = model_.Values();
      const int type =
          static_cast<int>(std::lround(v[BandParamId(b, BandField::kType)]));
      const int primary = model_.SelectedBand();
      // On the Mac, iPlug reports Command-click as left+right and
      // Control-click as mod.C.
      const bool context = (mod.R && !mod.L) || mod.C;
      const bool toggle = mod.L && mod.R;
      hold_.Cancel();
      pending_type_menu_ = -1;
      if (context) {
        OpenContextMenu(b);
      } else if (show_power_ && PowerRect(b).Contains(x, y)) {
        TogglePower(b, v);
      } else if (mod.S) {
        for (int i = std::min(b, primary); i <= std::max(b, primary); ++i) {
          extra_[i] = true;
        }
      } else if (toggle) {
        if (b != primary) extra_[b] = !extra_[b];
      } else {
        // The selected band's type menu opens on release, so a press and
        // hold (the band menu) can be told from a click.
        if (b == primary) {
          pending_type_menu_ = b;
          pending_type_ = type;
        } else {
          extra_.fill(false);
          model_.SelectBand(b);
        }
        hold_.Begin(x, y);
        hold_band_ = b;
      }
      SetDirty(false);
      return;
    }
  }

  void OnMouseDrag(float x, float y, float, float,
                   const iplug::igraphics::IMouseMod&) override {
    hold_.Move(x, y);
  }
  void OnMouseUp(float x, float y,
                 const iplug::igraphics::IMouseMod&) override {
    const int pending = pending_type_menu_;
    pending_type_menu_ = -1;
    if (hold_.End()) {
      OpenContextMenu(hold_band_);
    } else if (pending >= 0 && Cell(pending).Contains(x, y)) {
      OpenTypeMenu(pending, pending_type_);
    }
  }

  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    IControl::OnMouseOver(x, y, mod);
    hover_power_ = -1;
    for (int b = 0; b < kNumBands && show_power_; ++b) {
      if (PowerRect(b).Contains(x, y)) hover_power_ = b;
    }
  }
  void OnMouseOut() override {
    IControl::OnMouseOut();
    hover_power_ = -1;
  }

  void OnPopupMenuSelection(iplug::igraphics::IPopupMenu* menu, int) override {
    if (!menu || menu_band_ < 0) return;
    const int chosen = menu->GetChosenItemIdx();
    if (chosen < 0) return;
    if (menu == &context_menu_) return OnContextChoice(chosen);
    // The type menu: the types, a separator, then the band menu's items.
    if (chosen > menu_types_) return OnContextChoice(chosen - menu_types_ - 1);
    if (chosen == menu_types_) return;
    const int id = BandParamId(menu_band_, BandField::kType);
    model_.SetValueGesture(id, chosen / ParamTable()[id].max);
  }

  // Follows parameter changes and the selection.
  bool IsDirty() override {
    const bool changed = drawn_.Changed({model_.Values(), model_.SelectedBand(),
                                         extra_, hover_power_, show_power_});
    return changed || IControl::IsDirty();
  }

 private:
  static constexpr int kIconPoints = 72;
  static constexpr double kIconRangeDb = 15.0;  // Half height.

  // The curve of a band of `type` at typical settings (a boost for types
  // with a gain), 20 Hz - 20 kHz, in dB.
  static const std::array<float, kIconPoints>& IconCurve(BandType type) {
    static const auto curves = [] {
      std::array<std::array<float, kIconPoints>, kNumBandTypes> c{};
      const std::vector<double> freqs = DisplayFrequencies(kIconPoints);
      for (int t = 0; t < kNumBandTypes; ++t) {
        BandParams bp;
        bp.type = static_cast<BandType>(t);
        if (const auto m = SlotMappingFor(bp.type, Slot::kX)) bp.x = m->mid;
        if (const auto m = SlotMappingFor(bp.type, Slot::kZ)) bp.z = m->mid;
        if (const auto m = SlotMappingFor(bp.type, Slot::kY)) {
          bp.y = std::string(m->unit) == "dB" ? 12.0 : m->max * 0.5;
        }
        if (bp.type == BandType::kTilt) bp.z = 6.0;
        if (bp.type == BandType::kBp) bp.y = 6.0;
        // Flat weighting, so the upper formants show as clearly as F1.
        if (bp.type == BandType::kVowel) {
          bp.option = static_cast<int>(VowelWeighting::kFlat);
        }
        for (int i = 0; i < kIconPoints; ++i) {
          if (bp.type == BandType::kMatch) {
            // Stylized: a measured response, rolled off at both ends with
            // fine ripple.
            const double u = static_cast<double>(i) / (kIconPoints - 1);
            c[t][i] = static_cast<float>(
                -14.0 * std::pow(std::max(0.0, 0.25 - u) / 0.25, 2.0) -
                14.0 * std::pow(std::max(0.0, u - 0.8) / 0.2, 2.0) +
                3.0 * std::sin(2.0 * kPi * 7.0 * u) *
                    std::sin(2.0 * kPi * 2.0 * u + 0.5));
            continue;
          }
          if (bp.type == BandType::kVocoder) {
            // Stylized: an uneven, voice-like envelope.
            const double u = static_cast<double>(i) / (kIconPoints - 1);
            c[t][i] = static_cast<float>(
                9.0 * std::sin(2.0 * kPi * 2.3 * u) * std::sin(kPi * u) +
                4.0 * std::sin(2.0 * kPi * 5.1 * u + 1.0));
            continue;
          }
          if (bp.type == BandType::kComb) {
            // Stylized: five even teeth (the real ones crowd together on
            // the log axis).
            const double u = static_cast<double>(i) / (kIconPoints - 1);
            c[t][i] = static_cast<float>(
                12.0 *
                std::pow(0.5 + 0.5 * std::cos(2.0 * kPi * 5.0 * u), 6.0));
            continue;
          }
          const double mag = std::abs(BandParamsResponse(
              bp, 0.0, 0.0, 1.0, freqs[i], 48000.0, nullptr));
          c[t][i] = static_cast<float>(20.0 * std::log10(std::max(mag, 1e-6)));
        }
      }
      return c;
    }();
    return curves[static_cast<int>(type)];
  }

 public:
  // A small plot of a band type's curve at typical settings.
  static void DrawIcon(iplug::igraphics::IGraphics& g, BandType type,
                       const iplug::igraphics::IRECT& r,
                       const iplug::igraphics::IColor& color,
                       float thickness = 1.25f) {
    const std::array<float, kIconPoints>& c = IconCurve(type);
    g.DrawLine(theme::kGrid, r.L, r.MH(), r.R, r.MH());
    // The curve, clipped to the icon: an LP or HP leaves through the bottom
    // instead of running along it.
    auto point = [&](int i) {
      return std::pair<float, float>(r.L + r.W() * i / (kIconPoints - 1),
                                     static_cast<float>(c[i] / kIconRangeDb));
    };
    auto y_of = [&](float u) { return r.MH() - u * 0.5f * r.H(); };
    g.PathClear();
    bool pen = false;
    for (int i = 1; i < kIconPoints; ++i) {
      auto [x0, u0] = point(i - 1);
      auto [x1, u1] = point(i);
      // Clip the segment to |u| <= 1.
      float t0 = 0.f, t1 = 1.f;
      for (const float bound : {-1.f, 1.f}) {
        const float d0 = bound > 0.f ? bound - u0 : u0 - bound;
        const float d1 = bound > 0.f ? bound - u1 : u1 - bound;
        if (d0 < 0.f && d1 < 0.f) t1 = -1.f;  // Wholly outside.
        if (d0 < 0.f && d1 >= 0.f) t0 = std::max(t0, d0 / (d0 - d1));
        if (d0 >= 0.f && d1 < 0.f) t1 = std::min(t1, d0 / (d0 - d1));
      }
      if (t0 > t1) {
        pen = false;
        continue;
      }
      const float xa = x0 + (x1 - x0) * t0, ua = u0 + (u1 - u0) * t0;
      const float xb = x0 + (x1 - x0) * t1, ub = u0 + (u1 - u0) * t1;
      if (!pen || t0 > 0.f) g.PathMoveTo(xa, y_of(ua));
      g.PathLineTo(xb, y_of(ub));
      pen = t1 >= 1.f;
    }
    g.PathStroke(color, thickness);
  }

 private:
  iplug::igraphics::IRECT Cell(int band) const {
    return mRECT.SubRectHorizontal(kNumBands, band).GetHPadded(-2.f);
  }
  iplug::igraphics::IRECT PowerRect(int band) const {
    return Cell(band).GetFromRight(kPowerWidth);
  }

  void OpenTypeMenu(int band, int current) {
    const std::vector<std::string>& labels =
        ParamTable()[BandParamId(band, BandField::kType)].enum_labels;
    menu_.Clear();
    for (size_t i = 0; i < labels.size(); ++i) {
      menu_.AddItem(labels[i].c_str(), -1,
                    static_cast<int>(i) == current
                        ? iplug::igraphics::IPopupMenu::Item::kChecked
                        : iplug::igraphics::IPopupMenu::Item::kNoFlags);
    }
    menu_types_ = static_cast<int>(labels.size());
    menu_.AddSeparator();
    AddContextItems(menu_, band);
    menu_band_ = band;
    GetUI()->CreatePopupMenu(*this, menu_, Cell(band));
  }

  // The bands a context action on `band` applies to: the selection if the
  // band is in it, else just the band.
  std::vector<int> TargetsFor(int band) const {
    const std::vector<int> sel = Selection();
    for (int b : sel) {
      if (b == band) return sel;
    }
    return {band};
  }

  // Bypass every target to the opposite of the clicked band's state.
  void TogglePower(int band, const ParamValues& v) {
    const bool bypass = v[BandParamId(band, BandField::kBypass)] < 0.5;
    ParamValues next = v;
    for (int b : TargetsFor(band)) {
      next[BandParamId(b, BandField::kBypass)] = bypass ? 1.0 : 0.0;
    }
    model_.SetValuesGesture(next);
  }

  enum ContextItem {
    kCopy,
    kPasteAll,
    kPasteShape,
    kPasteDynamics,
    kSep1,
    kBypassItem,
    kSep2,
    kSelectAll,
  };

  void OpenContextMenu(int band) {
    context_menu_.Clear();
    AddContextItems(context_menu_, band);
    menu_band_ = band;
    GetUI()->CreatePopupMenu(*this, context_menu_, Cell(band));
  }

  // The band menu's items (in ContextItem order), for `band` or the
  // selection it's in.
  void AddContextItems(iplug::igraphics::IPopupMenu& menu, int band) {
    namespace ig = iplug::igraphics;
    const std::vector<int> targets = TargetsFor(band);
    const std::string where = targets.size() > 1
                                  ? std::to_string(targets.size()) + " Bands"
                                  : "Band " + std::to_string(band + 1);
    const int paste_flags = actions_.can_paste && actions_.can_paste()
                                ? ig::IPopupMenu::Item::kNoFlags
                                : ig::IPopupMenu::Item::kDisabled;
    menu.AddItem(("Copy Band " + std::to_string(band + 1)).c_str());
    menu.AddItem(("Paste to " + where).c_str(), -1, paste_flags);
    menu.AddItem(("Paste Shape to " + where).c_str(), -1, paste_flags);
    menu.AddItem(("Paste Dynamics to " + where).c_str(), -1, paste_flags);
    menu.AddSeparator();
    menu.AddItem(("Bypass " + where).c_str());
    menu.AddSeparator();
    menu.AddItem("Select All Bands");
  }

  void OnContextChoice(int item) {
    const std::vector<int> targets = TargetsFor(menu_band_);
    const ParamValues v = model_.Values();
    ParamValues next = v;
    switch (item) {
      case kCopy:
        if (actions_.copy) actions_.copy(menu_band_);
        break;
      case kPasteAll:
      case kPasteShape:
      case kPasteDynamics:
        if (actions_.paste) actions_.paste(item - kPasteAll, targets);
        break;
      case kBypassItem:
        for (int b : targets) next[BandParamId(b, BandField::kBypass)] = 1.0;
        model_.SetValuesGesture(next);
        break;
      case kSelectAll:
        SelectAll();
        break;
      default:
        break;
    }
    SetDirty(false);
  }

  static constexpr float kPowerWidth = 22.f;
  HoldGesture hold_;
  int hold_band_ = -1;
  int pending_type_menu_ = -1;  // The type menu to open on release.
  int pending_type_ = 0;
  int menu_types_ = 0;  // Type items at the top of the type menu.
  EditorModel& model_;
  Actions actions_;
  std::array<bool, kNumBands> extra_{};
  iplug::igraphics::IPopupMenu menu_;
  iplug::igraphics::IPopupMenu context_menu_;
  DrawnState<std::tuple<ParamValues, int, std::array<bool, kNumBands>, int,
                        bool>>
      drawn_;
  int menu_band_ = -1;
  bool show_power_ = true;
  int hover_power_ = -1;
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_UI_BAND_RIBBON_H_
