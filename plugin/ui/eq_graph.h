#ifndef ALLSTOPSEQ_PLUGIN_UI_EQ_GRAPH_H_
#define ALLSTOPSEQ_PLUGIN_UI_EQ_GRAPH_H_

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "IControl.h"
#include "dsp/bands/band_design.h"
#include "dsp/bands/band_processor.h"
#include "dsp/bands/match.h"
#include "dsp/dynamics/tracker.h"
#include "model/assignment_check.h"
#include "model/response_curves.h"
#include "model/slot_mapping.h"
#include "plugin/ui/editor_model.h"
#include "plugin/ui/theme.h"

namespace eeq {

// The EQ graph (ABOUT.md section 4): log-frequency grid, per-band curves, the
// composite curve, and draggable band nodes.  Dynamic bands also show a
// ghost composite at full dynamics (D = 1) and a live composite at the
// current group control values.
//
// Nodes: frequency bands drag frequency (horizontal, in Hz) and gain
// (vertical, in dB); filters sit on their curve at the cutoff; Vowel drags
// Morph and Formant Gain; Fletcher-Munson is pinned at 1 kHz and drags
// Phon.  The wheel adjusts Q (Tract Scale for Vowel, Width for
// Band Shelf).  A selected Band Shelf also shows handles at its edges (the
// half-gain points); dragging one moves that edge and keeps the other fixed.
// Double-clicking a node turns its band on or off (Bypass).
//
// The selected band shows where each Dyn assignment takes it at full
// dynamics as a ring labeled A or B; dragging the ring sets that Dyn Range
// along the target's axis: vertical for Gain, horizontal for Freq and
// Morph; the other axis moves the node.  While the ring is too close to the
// node to grab (e.g. Range 0), a small A or B tab beside the node takes its
// place; dragging it away from 0 assigns the band to its Dyn Group.
// Option-dragging a node also sets its Dyn Range, and Cmd-dragging (Ctrl on
// Windows) its Dyn B Range.
class EqGraph final : public iplug::igraphics::IControl {
 public:
  static inline const iplug::igraphics::IColor kSplitColor = theme::kGain;
  static inline const iplug::igraphics::IColor kResidualColor = theme::kText;

  static constexpr double kMinHz = 20.0;
  static constexpr double kMaxHz = 20000.0;
  static constexpr double kRangeDb = 18.0;
  static constexpr float kNodeRadius = 7.5f;
  static constexpr float kEdgeHalfW = 2.5f;
  static constexpr float kEdgeHalfH = 7.f;
  static constexpr float kTabRadius = 6.5f;
  // How far from a node, Dyn handle or edge a click (or finger) still grabs
  // it, when it isn't on one: the nearest within reach wins.
  static constexpr float kGrabRadius = 22.f;
  // Below this |Global Scale|, dragging a node doesn't change its gain.
  static constexpr double kMinDragGainScale = 0.05;

  EqGraph(const iplug::igraphics::IRECT& bounds, EditorModel& model)
      : IControl(bounds), model_(model) {}

  void OnResize() override {
    freqs_.clear();
    if (grid_layer_) grid_layer_->Invalidate();
    curves_stale_ = true;
  }

  enum class AnalyzerMode { kOff, kPre, kPost, kPreAndPost };

  // Whether any active band moves with group g, and the gain change (dB)
  // its bands apply right now: the largest deviation of their combined
  // response from the static one, negative for a cut.  As of Refresh().
  bool group_active(int g) const { return group_active_[g]; }
  float group_gain_db(int g) const { return group_gain_db_[g]; }

  // Display frequencies of the curves (also used for the analyzer).
  const std::vector<double>& freqs() const { return freqs_; }

  // Spectra (dBFS, tilted) at freqs(); empty vectors hide them.  `sc` is
  // the sidechain's, shown whatever the mode.
  void SetSpectrum(AnalyzerMode mode, const std::vector<float>& pre,
                   const std::vector<float>& post,
                   const std::vector<float>& sc) {
    if (mode == analyzer_mode_ && pre == spectrum_pre_ &&
        post == spectrum_post_ && sc == spectrum_sc_) {
      return;
    }
    analyzer_mode_ = mode;
    spectrum_pre_ = pre;
    spectrum_post_ = post;
    spectrum_sc_ = sc;
    SetDirty(false);
  }

  // Called from the plugin's idle loop.
  void Refresh() {
    if (!readout_.empty() && !readout_held_ &&
        std::chrono::steady_clock::now() >= readout_until_) {
      readout_.clear();
      SetDirty(false);
    }
    const ParamValues v = model_.Values();
    const GroupControls live = model_.LiveControls();
    const LiveBands bands = model_.LiveBandState();
    const MatchCurves match = model_.Match();
    const int points = std::max(32, static_cast<int>(mRECT.W() / 2.f));
    // The settings move the static curves (and redraw their layer); the
    // live dynamics move only the live ones, when a band follows a group.
    const bool settings_changed = v != values_ || !(match == match_) ||
                                  freqs_.size() != static_cast<size_t>(points) ||
                                  model_.SampleRate() != sample_rate_;
    const bool live_changed = live != live_ || bands != live_bands_;
    live_ = live;
    live_bands_ = bands;
    if (!settings_changed && !(live_changed && any_dynamic_)) return;
    if (settings_changed) {
      values_ = v;
      match_ = match;
      sample_rate_ = model_.SampleRate();
      if (freqs_.size() != static_cast<size_t>(points)) {
        freqs_ = DisplayFrequencies(points, kMinHz, kMaxHz);
      }
      params_ = BuildEngineParams(values_, false);
      params_.match = match_;
      ComputeChainResponse(params_, GroupControls{}, sample_rate_, freqs_,
                           static_);
      any_dynamic_ = false;
      group_active_.fill(false);
      group_gain_db_.fill(0.f);
      for (const BandParams& bp : params_.bands) {
        if (bp.bypass) continue;
        // A Vocoder moves with its source.
        if (bp.type == BandType::kVocoder) any_dynamic_ = true;
        for (int g = 0; g < kNumGroups; ++g) {
          if (!SubscribesTo(bp, g)) continue;
          any_dynamic_ = true;
          group_active_[g] = true;
        }
      }
      if (any_dynamic_) {
        GroupControls full;
        full.fill(1.0);
        ComputeChainResponse(params_, full, sample_rate_, freqs_, ghost_);
      }
      curves_stale_ = true;
    }
    if (any_dynamic_) {
      ComputeChainResponse(params_, live_, sample_rate_, freqs_, live_curves_,
                           &live_bands_);
      ComputeGroupGains();
    }
    ComputeLiveMarkers();
    SetDirty(false);
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    // Cached layers: the background and grid (redrawn on resize), and the
    // curves that only the settings move (redrawn when they or the
    // selection change).  The analyzer and the live curves draw between and
    // over them every frame.
    if (!g.CheckLayer(grid_layer_)) {
      g.StartLayer(this, mRECT);
      g.FillRect(theme::kBackground, mRECT);
      DrawGrid(g);
      grid_layer_ = g.EndLayer();
    }
    g.DrawLayer(grid_layer_);
    if (freqs_.empty()) return;  // Not refreshed yet.
    DrawSpectrum(g);

    const int selected = model_.SelectedBand();
    if (selected != curves_selected_) {
      curves_selected_ = selected;
      curves_stale_ = true;
    }
    if (curves_stale_ || !g.CheckLayer(curves_layer_)) {
      g.StartLayer(this, mRECT);
      DrawStaticCurves(g, selected);
      curves_layer_ = g.EndLayer();
      curves_stale_ = false;
    }
    g.DrawLayer(curves_layer_);
    if (selected >= 0) DrawHarmonicTicks(g, selected);
    if (!static_.split_db.empty()) {
      DrawSplitCurves(g);
    } else if (any_dynamic_) {
      StrokeCurve(g, live_curves_.total_db, theme::kAccent, 2.f);
    }

    DrawLiveMarkers(g);

    if (selected >= 0) {
      for (int side = 0; side < 2; ++side) {
        const std::optional<ig::IVec2> e = EdgePosition(selected, side);
        if (!e) continue;
        g.FillRoundRect(theme::BandColor(selected),
                        ig::IRECT(e->x - kEdgeHalfW, e->y - kEdgeHalfH,
                                  e->x + kEdgeHalfW, e->y + kEdgeHalfH),
                        1.5f);
      }
    }
    if (selected >= 0) DrawDynNodes(g, selected);
    for (int b = 0; b < kNumBands; ++b) {
      const std::optional<ig::IVec2> p = ShownNodePosition(b);
      if (!p) continue;
      const ig::IColor color = theme::BandColor(b);
      const bool bypassed = params_.bands[b].bypass;
      g.FillCircle(color.WithOpacity(bypassed ? 0.35f : 1.f), p->x, p->y,
                   kNodeRadius);
      if (b == selected) {
        g.DrawCircle(theme::kText, p->x, p->y, kNodeRadius + 2.5f, nullptr,
                     1.5f);
      }
      const std::string label = std::to_string(b + 1);
      g.DrawText(
          theme::Text(theme::kSmall, theme::kBackground, ig::EAlign::Center),
          label.c_str(), ig::IRECT(p->x - 8, p->y - 6, p->x + 8, p->y + 6));
    }
    DrawReadout(g);
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    const Pick pick = PickAt(x, y);
    last_down_ = Click{x, y, pick};
    drag_edge_ = pick.kind == Pick::kEdge ? pick.index : -1;
    if (drag_edge_ >= 0) {
      drag_band_ = model_.SelectedBand();
      const std::array<double, 2> edges = ShelfEdges(drag_band_);
      drag_x_ = FreqToX(edges[drag_edge_]);
      drag_fixed_hz_ = edges[1 - drag_edge_];
      for (int id : DragParams(drag_band_)) model_.BeginEdit(id);
      return;
    }
    drag_dyn_ = pick.kind == Pick::kDyn ? pick.index : -1;
    if (drag_dyn_ >= 0 && mod.A && HandleGroup(drag_dyn_) >= 0) {
      // Option on a Dyn handle: the group's Threshold (Rise in Transient)
      // up and down, and its Attack sideways.
      const int group = HandleGroup(drag_dyn_);
      drag_dyn_ = -1;
      const ParamValues v = model_.Values();
      const bool transient =
          std::lround(v[GroupParamId(group, GroupField::kDetect)]) ==
          static_cast<int>(DetectMode::kTransient);
      drag_group_id_ = GroupParamId(
          group, transient ? GroupField::kRise : GroupField::kThreshold);
      drag_group_weight_ = 1.0;
      drag_group_plain_ = v[drag_group_id_];
      drag_attack_id_ = GroupParamId(group, GroupField::kAttack);
      drag_attack_plain_ = v[drag_attack_id_];
      model_.BeginEdit(drag_group_id_);
      model_.BeginEdit(drag_attack_id_);
      ShowReadout(GroupDragText(), x, y, true);
      return;
    }
    drag_band_ = drag_dyn_ >= 0                ? model_.SelectedBand()
                 : pick.kind == Pick::kNode ? pick.index
                                            : -1;
    if (drag_band_ < 0) return;
    model_.SelectBand(drag_band_);
    // Drag relative to the node's own position, so it doesn't jump.
    const auto p = NodePosition(drag_band_);
    drag_x_ = p ? p->x : x;
    drag_y_ = p ? p->y : y;
    if (drag_dyn_ < 0) drag_dyn_ = mod.A ? 0 : DynBModifier(mod) ? 1 : -1;
    if (drag_dyn_ >= 0) {
      // An assignment that's off starts from Range 0 and turns on once the
      // drag moves it.
      drag_dyn_off_ = values_[DynOnId(drag_band_, drag_dyn_)] < 0.5;
      drag_range_ =
          drag_dyn_off_
              ? 0.0
              : SlotToPhysical(DynRangeMapping(DynTargetOf(drag_dyn_)),
                               values_[DynRangeId(drag_band_, drag_dyn_)]);
      for (int id : DragParams(drag_band_)) model_.BeginEdit(id);
      ShowReadout(DragText(), x, y, true);
      return;
    }
    for (int id : DragParams(drag_band_)) model_.BeginEdit(id);
    ShowReadout(DragText(), x, y, true);
  }

  void OnMouseDrag(float x, float y, float dx, float dy,
                   const iplug::igraphics::IMouseMod& mod) override {
    const float gear = mod.S ? 0.1f : 1.f;
    if (dx != 0.f || dy != 0.f) last_down_.reset();  // A drag, not a click.
    if (drag_group_id_ >= 0) {
      // On the graph's dB scale, up raises it; the parameter moves by T_eff's
      // move over its weight, accumulated unsnapped.
      const ParamSpec& spec = ParamTable()[drag_group_id_];
      drag_group_plain_ = std::clamp(
          drag_group_plain_ - dy * gear * 2.0 * kRangeDb / mRECT.H() /
                                  std::max(drag_group_weight_, 0.05),
          spec.min, spec.max);
      SetPlain(drag_group_id_, drag_group_plain_);
      // Right lengthens Attack: double per 80 px.
      const ParamSpec& attack = ParamTable()[drag_attack_id_];
      drag_attack_plain_ =
          std::clamp(drag_attack_plain_ * std::exp2(dx * gear / 80.0),
                     attack.min, attack.max);
      SetPlain(drag_attack_id_, drag_attack_plain_);
      ShowReadout(GroupDragText(), x, y, true);
      return;
    }
    if (drag_band_ < 0) return;
    drag_x_ += dx * gear;
    drag_y_ += dy * gear;
    if (drag_dyn_ >= 0) {
      DragDynRange(dx * gear, dy * gear);
    } else if (drag_edge_ >= 0) {
      DragEdge();
    } else {
      DragNodeX(dx * gear, /*snap=*/!mod.S);
      DragNodeY(dy * gear);
    }
    Refresh();
    ShowReadout(DragText(), x, y, true);
  }

  void OnMouseUp(float x, float y,
                 const iplug::igraphics::IMouseMod& mod) override {
    readout_held_ = false;
    readout_until_ = std::chrono::steady_clock::now();
    if (drag_group_id_ >= 0) {
      model_.EndEdit(drag_group_id_);
      model_.EndEdit(drag_attack_id_);
      drag_group_id_ = -1;
      SetDirty(false);
      return;
    }
    if (drag_band_ < 0) return;
    for (int id : DragParams(drag_band_)) model_.EndEdit(id);
    drag_band_ = -1;
    drag_edge_ = -1;
    drag_dyn_ = -1;
    SetDirty(false);
  }

  // Hovering a Dyn handle shows what it does.
  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    IControl::OnMouseOver(x, y, mod);
    const int dyn = HitDynHandle(x, y);
    if (dyn >= 0) {
      const bool gain = DynTargetOfSelected(dyn) == DynTarget::kGain;
      ShowReadout(std::string(dyn == 0 ? "A" : "B") + ": drag " +
                      (gain ? "Max" : "Amount") + " \xc2\xb7 scroll " +
                      (gain ? "Ratio" : "Span") +
                      " \xc2\xb7 Option-drag Threshold/Attack \xc2\xb7 "
                      "Option-scroll Knee",
                  x, y, true);
      hint_shown_ = true;
    } else if (hint_shown_) {
      hint_shown_ = false;
      readout_held_ = false;
      readout_until_ = std::chrono::steady_clock::now();
    }
  }

  void OnMouseOut() override {
    IControl::OnMouseOut();
    if (hint_shown_) {
      hint_shown_ = false;
      readout_.clear();
      readout_held_ = false;
      SetDirty(false);
    }
  }

  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod,
                    float d) override {
    // A trackpad sends events without movement (as a gesture starts and
    // ends, or moves sideways); they change nothing.
    if (d == 0.f) return;
    // On a Dyn handle: its group's Ratio (Gain) or Span (other targets), or
    // with Option its Knee.
    if (const int dyn = HitDynHandle(x, y); dyn >= 0) {
      const int group = HandleGroup(dyn);
      if (group < 0) return;
      // The Ratio control is also the Span (D22).
      const bool span = !mod.A && DynTargetOfSelected(dyn) != DynTarget::kGain;
      const GroupField f = mod.A ? GroupField::kKnee : GroupField::kRatio;
      const int id = GroupParamId(group, f);
      const ParamSpec& spec = ParamTable()[id];
      // Continue from the unsnapped value the last scroll left, if nothing
      // else has moved it, so a trackpad's small steps add up across the
      // detents (instead of each rounding back, or jumping a whole one).
      const double current = model_.Values()[id];
      const double v =
          id == wheel_id_ && current == wheel_set_ ? wheel_raw_ : current;
      double next = v;
      if (span) {
        // In dB of Span: 1 dB per notch (0.25 with Shift).
        const double from = SpanForRatio(v);
        const double to = std::max(
            0.0, (std::isfinite(from) ? from : kSpanPerRatio * 2.0) +
                     d * (mod.S ? 0.25 : 1.0));
        next = RatioForSpan(to);
      } else if (f == GroupField::kRatio) {
        // In ratio steps: about 10% per notch (1% with Shift).
        next = v * std::pow(mod.S ? 1.01 : 1.1, d);
      } else {
        next = v + d * (mod.S ? 0.25 : 1.0);  // dB
      }
      next = std::clamp(next, spec.min, spec.max);
      model_.SetValueGesture(id, ToNormalized(id, next));
      wheel_id_ = id;
      wheel_raw_ = next;
      wheel_set_ = model_.Values()[id];
      Refresh();
      ShowReadout(GroupParamText(id), x, y, false);
      return;
    }
    int band = NodeAt(x, y);
    if (band < 0) band = model_.SelectedBand();
    if (band >= 0 && DynBModifier(mod)) {
      ScrollDynRange(band, x, y, mod, d);
      return;
    }
    if (band < 0 || !SlotMappingFor(params_.bands[band].type, Slot::kZ)) {
      return;
    }
    const int z_id = BandParamId(band, BandField::kZ);
    const double step = mod.S ? 0.002 : 0.02;
    model_.SetValueGesture(z_id,
                           std::clamp(values_[z_id] + d * step, 0.0, 1.0));
    Refresh();
    ShowReadout(ParamText(z_id), x, y, false);
  }

  // Double-clicking a node turns its band on or off (Bypass), as in
  // FabFilter Pro-Q; elsewhere it does nothing (not IControl's reset).
  void OnMouseDblClick(float x, float y,
                       const iplug::igraphics::IMouseMod&) override {
    const int band = NodeAt(x, y);
    if (band < 0) return;
    const int id = BandParamId(band, BandField::kBypass);
    model_.SetValueGesture(id, values_[id] >= 0.5 ? 0.0 : 1.0);
    model_.SelectBand(band);
    Refresh();
  }

 private:
  // Cmd on Mac (which iPlug reports as both buttons) or Ctrl.
  static bool DynBModifier(const iplug::igraphics::IMouseMod& mod) {
    return mod.C || (mod.L && mod.R);
  }

  // The group Dyn assignment `dyn` of the selected band follows, if it uses
  // the gain computer (a level or Spectrum group), else -1.
  int HandleGroup(int dyn) const {
    const int band = model_.SelectedBand();
    if (band < 0) return -1;
    const BandParams& bp = params_.bands[band];
    const int g = dyn == 0 ? bp.dyn_group : bp.dyn_b_group;
    if (g < 0 || g >= kNumGroups) return -1;
    return UsesGainComputer(params_.groups[g].detect) ? g : -1;
  }
  DynTarget DynTargetOfSelected(int dyn) const {
    const BandParams& bp = params_.bands[std::max(0, model_.SelectedBand())];
    return dyn == 0 ? bp.dyn_target : bp.dyn_b_target;
  }

  double ToNormalized(int id, double plain) {
    return GetDelegate()->GetParam(id)->ToNormalized(plain);
  }
  void SetPlain(int id, double plain) { model_.SetEdit(id, ToNormalized(id, plain)); }

  // "1.20 kHz", "+3.25 dB", for the readout.
  std::string ParamText(int id) const {
    const ParamValues v = model_.Values();
    return FormatParamValue(v, id, v[id]);
  }
  // "G1 Ratio 4.0:1".
  std::string GroupParamText(int id) const {
    std::string name = ParamTable()[id].name;
    // The Ratio control shown as a Span (D22).
    if (ParamTable()[id].unit == kRatioUnit &&
        GroupRatioUse(model_.Values(), RatioGroup(id)).shows_span()) {
      name = name.substr(0, name.find(' ')) + " Span";
    }
    return name + " " + ParamText(id);
  }
  // "G1 Threshold -20.00 dB · Attack 5.0 ms".
  std::string GroupDragText() const {
    return GroupParamText(drag_group_id_) + "  \xc2\xb7  Attack " +
           ParamText(drag_attack_id_);
  }
  // Command-scroll on a node: its Dyn A Max (Amount), 1 dB per notch for a
  // Gain target or 1/50 of the full range otherwise; Shift a quarter of it.
  // An assignment that's off turns on once it's moved.
  void ScrollDynRange(int band, float x, float y,
                      const iplug::igraphics::IMouseMod& mod, float d) {
    const DynTarget target = params_.bands[band].dyn_target;
    const SlotMapping m = DynRangeMapping(target);
    const int id = DynRangeId(band, 0), on_id = DynOnId(band, 0);
    const bool off = values_[on_id] < 0.5;
    const double v = off ? 0.0 : SlotToPhysical(m, values_[id]);
    const double step =
        (target == DynTarget::kGain ? 1.0 : (m.max - m.min) / 50.0) *
        (mod.S ? 0.25 : 1.0);
    const double next = std::clamp(v + d * step, m.min, m.max);
    if (off && next == 0.0) return;
    model_.SelectBand(band);
    if (off) model_.SetValueGesture(on_id, 1.0);
    model_.SetValueGesture(id, SlotFromPhysical(m, next));
    Refresh();
    ShowReadout(std::string("A ") +
                    (target == DynTarget::kGain ? "Max " : "Amount ") +
                    ParamText(id),
                x, y, false);
  }
  // What the current band drag edits.
  std::string DragText() const {
    if (drag_band_ < 0) return {};
    const auto id = [&](BandField f) { return BandParamId(drag_band_, f); };
    if (drag_dyn_ >= 0) {
      const bool gain = DynTargetOf(drag_dyn_) == DynTarget::kGain;
      return std::string(drag_dyn_ == 0 ? "A " : "B ") +
             (gain ? "Max " : "Amount ") +
             ParamText(DynRangeId(drag_band_, drag_dyn_));
    }
    const BandParams& bp = params_.bands[drag_band_];
    std::string text;
    if (SlotMappingFor(bp.type, Slot::kX)) text = ParamText(id(BandField::kX));
    const bool q = drag_edge_ >= 0 || DragsQ(bp);
    const BandField second = q ? BandField::kZ : BandField::kY;
    if (SlotMappingFor(bp.type, q ? Slot::kZ : Slot::kY)) {
      if (!text.empty()) text += "  \xc2\xb7  ";
      text += ParamText(id(second));
    }
    return text;
  }

  void ShowReadout(std::string text, float x, float y, bool held) {
    readout_ = std::move(text);
    readout_x_ = x;
    readout_y_ = y;
    readout_held_ = held;
    readout_until_ =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
    SetDirty(false);
  }

  void DrawReadout(iplug::igraphics::IGraphics& g) const {
    namespace ig = iplug::igraphics;
    if (readout_.empty()) return;
    const ig::IText text = theme::Text(theme::kSmall, theme::kText);
    ig::IRECT bounds;
    g.MeasureText(text, readout_.c_str(), bounds);
    const float w = bounds.W() + 12.f, h = 18.f;
    // Above and right of the pointer, kept inside the graph.
    float l = std::clamp(readout_x_ + 12.f, mRECT.L + 2.f, mRECT.R - w - 2.f);
    float t = readout_y_ - h - 12.f;
    if (t < mRECT.T + 2.f) t = readout_y_ + 16.f;
    const ig::IRECT r(l, t, l + w, t + h);
    g.FillRoundRect(theme::kBackground.WithOpacity(0.9f), r, 3.f);
    g.DrawRoundRect(theme::kBorder, r, 3.f);
    g.DrawText(theme::Text(theme::kSmall, theme::kText, ig::EAlign::Center),
               readout_.c_str(), r);
  }

  // Dyn assignment `dyn` (0 = A, 1 = B) of the dragged band.
  static int DynRangeId(int band, int dyn) {
    return BandParamId(band,
                       dyn == 0 ? BandField::kDynRange : BandField::kDynBRange);
  }
  static int DynOnId(int band, int dyn) {
    return BandParamId(band, dyn == 0 ? BandField::kDynOn : BandField::kDynBOn);
  }
  DynTarget DynTargetOf(int dyn) const {
    const BandParams& bp = params_.bands[drag_band_];
    return dyn == 0 ? bp.dyn_target : bp.dyn_b_target;
  }

  // Moves the dragged Dyn Range with the pointer, in the units of the axis
  // its target moves the node along.
  // Moves the dragged band's node horizontally (Freq or Morph) to drag_x_;
  // `dx` is the step, for slots that move relatively.  With `snap`, a
  // band tracking a Pitch group snaps to a harmonic tick when near one.
  void DragNodeX(float dx, bool snap) {
    const BandParams& bp = params_.bands[drag_band_];
    const int x_id = BandParamId(drag_band_, BandField::kX);
    if (const auto m = SlotMappingFor(bp.type, Slot::kX)) {
      if (std::string(m->unit) == "Hz") {
        double hz = XToFreq(drag_x_);
        if (snap && TracksPitch(values_, drag_band_)) {
          hz = SnapToHarmonic(hz);
        }
        model_.SetEdit(x_id, SlotFromPhysical(*m, hz));
      } else {  // Vowel morph: full width = full range.
        model_.SetEdit(x_id,
                       std::clamp(values_[x_id] + dx / mRECT.W(), 0.0, 1.0));
      }
    }
  }

  // `hz`, or the harmonic of 27.5 Hz whose tick (DrawHarmonicTicks) is
  // within a few pixels of it; less near where the ticks crowd together.
  double SnapToHarmonic(double hz) const {
    constexpr float kSnapPx = 6.f;
    const double n = std::max(1.0, std::round(hz / Tracker::kPitchRefHz));
    const float x = FreqToX(hz), xn = FreqToX(n * Tracker::kPitchRefHz);
    const float gap = FreqToX((n + 1) * Tracker::kPitchRefHz) - xn;
    const float reach = std::min(kSnapPx, gap / 3.f);
    if (gap < 3.f || std::abs(x - xn) > reach) return hz;
    return n * Tracker::kPitchRefHz;
  }

  // Moves the dragged band's node vertically (Gain, or Q for LP and HP) to
  // drag_y_; `dy` is the step, for slots that move relatively.
  void DragNodeY(float dy) {
    const BandParams& bp = params_.bands[drag_band_];
    const int y_id = BandParamId(drag_band_, BandField::kY);
    if (DragsQ(bp)) {
      const SlotMapping q = *SlotMappingFor(bp.type, Slot::kZ);
      model_.SetEdit(
          BandParamId(drag_band_, BandField::kZ),
          SlotFromPhysical(
              q, std::pow(10.0, YToDb(drag_y_) / QDbScale(drag_band_))));
    } else if (const auto m = SlotMappingFor(bp.type, Slot::kY)) {
      // The node is drawn at the scaled gain; near zero Scale it can't
      // move the curve, so leave the gain alone.
      const double k = GainScale(drag_band_);
      if (std::abs(k) >= kMinDragGainScale) {
        if (std::string(m->unit) == "dB") {
          model_.SetEdit(y_id, SlotFromPhysical(*m, YToDb(drag_y_) / k));
        } else {  // Phon: full height = full range.
          model_.SetEdit(
              y_id, std::clamp(values_[y_id] - dy / mRECT.H() / k, 0.0, 1.0));
        }
      }
    }
  }

  // Dragging a Dyn handle sets its range along the target's axis; the other
  // axis moves the node, as dragging the node would.
  void DragDynRange(float dx, float dy) {
    const DynTarget target = DynTargetOf(drag_dyn_);
    const double oct_per_px = std::log2(kMaxHz / kMinHz) / mRECT.W();
    switch (target) {
      case DynTarget::kGain:
        drag_range_ -= dy * 2.0 * kRangeDb / mRECT.H();
        DragNodeX(dx, /*snap=*/true);
        break;
      case DynTarget::kFreq:
        drag_range_ += dx * oct_per_px;
        DragNodeY(dy);
        break;
      case DynTarget::kShape: {
        // Full height = the full Amount range.
        const SlotMapping m = DynRangeMapping(target);
        drag_range_ -= dy / mRECT.H() * (m.max - m.min);
        DragNodeX(dx, /*snap=*/true);
        break;
      }
      case DynTarget::kMorph:
        DragNodeY(dy);
        if (params_.bands[drag_band_].type == BandType::kVowel) {
          // As the node's own Morph drag: full width = full range.
          const SlotMapping m = *SlotMappingFor(BandType::kVowel, Slot::kX);
          drag_range_ += dx / mRECT.W() * (m.max - m.min);
        } else {  // Width, octaves.
          drag_range_ += dx * oct_per_px;
        }
        break;
    }
    const SlotMapping m = DynRangeMapping(target);
    drag_range_ = std::clamp(drag_range_, m.min, m.max);
    if (drag_dyn_off_ && drag_range_ != 0.0) {
      model_.SetEdit(DynOnId(drag_band_, drag_dyn_), 1.0);
      drag_dyn_off_ = false;
    }
    model_.SetEdit(DynRangeId(drag_band_, drag_dyn_),
                   SlotFromPhysical(m, drag_range_));
  }

  // Where Dyn assignment `dyn` alone takes a band's node at full dynamics.
  std::optional<iplug::igraphics::IVec2> DynNodePosition(int band,
                                                         int dyn) const {
    BandParams bp = params_.bands[band];
    if ((dyn == 0 ? bp.dyn_range : bp.dyn_b_range) == 0.0) return std::nullopt;
    const ResolvedBand rb =
        ResolveBand(bp, dyn == 0 ? 1.0 : 0.0, dyn == 0 ? 0.0 : 1.0,
                    params_.global.global_scale);
    bp.x = rb.x, bp.y = rb.y, bp.z = rb.z;
    return ShownNodePosition(band, bp);
  }

  // The grab handle for a band's Dyn assignment `dyn`: its full-dynamics
  // ring, or, while that is too close to the node to grab (e.g. Range 0, no
  // assignment yet), a tab beside the node (A to the lower left, B to the
  // lower right; above if there's no room below).
  struct DynHandle {
    iplug::igraphics::IVec2 pos;
    bool ring;
  };
  std::optional<DynHandle> DynHandlePosition(int band, int dyn) const {
    if (band < 0) return std::nullopt;
    if (params_.bands[band].bypass) return std::nullopt;
    const std::optional<iplug::igraphics::IVec2> p = ShownNodePosition(band);
    if (!p) return std::nullopt;
    const std::optional<iplug::igraphics::IVec2> q = DynNodePosition(band, dyn);
    if (q && std::hypot(q->x - p->x, q->y - p->y) >= 2.f * kNodeRadius + 4.f) {
      return DynHandle{*q, true};
    }
    constexpr float kDx = 15.f, kDy = 13.f;
    const float y = p->y + kDy + kTabRadius < mRECT.B ? p->y + kDy : p->y - kDy;
    return DynHandle{{p->x + (dyn == 0 ? -kDx : kDx), y}, false};
  }

  // 0 = A, 1 = B for the selected band's Dyn handle under the pointer, or
  // -1.
  int HitDynHandle(float x, float y) const {
    for (int dyn = 0; dyn < 2; ++dyn) {
      const auto h = DynHandlePosition(model_.SelectedBand(), dyn);
      if (h && std::hypot(h->pos.x - x, h->pos.y - y) <=
                   (h->ring ? kNodeRadius : kTabRadius) + 3.f) {
        return dyn;
      }
    }
    return -1;
  }

  // The selected band's Dyn handles, joined to its node.
  void DrawDynNodes(iplug::igraphics::IGraphics& g, int band) {
    namespace ig = iplug::igraphics;
    const std::optional<ig::IVec2> p = ShownNodePosition(band);
    if (!p) return;
    const ig::IColor color = theme::BandColor(band);
    for (int dyn = 0; dyn < 2; ++dyn) {
      const std::optional<DynHandle> h = DynHandlePosition(band, dyn);
      if (!h) continue;
      const bool dragging = drag_band_ == band && drag_dyn_ == dyn;
      const float r = h->ring ? kNodeRadius : kTabRadius;
      g.DrawLine(color.WithOpacity(h->ring ? 0.5f : 0.3f), p->x, p->y, h->pos.x,
                 h->pos.y);
      g.FillCircle(theme::kBackground, h->pos.x, h->pos.y, r);
      g.DrawCircle(color, h->pos.x, h->pos.y, r, nullptr,
                   dragging ? 2.f : 1.25f);
      g.DrawText(
          theme::Text(theme::kSmall, color, ig::EAlign::Center),
          dyn == 0 ? "A" : "B",
          ig::IRECT(h->pos.x - 8, h->pos.y - 6, h->pos.x + 8, h->pos.y + 6));
    }
  }

  // Where a band's frequency has moved to, for bands whose dynamics move it
  // away from their node (e.g. Dyn Target Freq following pitch).
  void ComputeLiveMarkers() {
    live_marker_hz_.fill(0.0);
    for (int b = 0; b < kNumBands; ++b) {
      const BandParams& bp = params_.bands[b];
      if (bp.bypass) continue;
      const auto m = SlotMappingFor(bp.type, Slot::kX);
      if (!m || std::string(m->unit) != "Hz") continue;
      const double hz =
          ResolveBand(bp, live_bands_[b].control[0], live_bands_[b].control[1],
                      params_.global.global_scale)
              .x;
      // Only once it is visibly apart from the node.
      if (std::abs(std::log2(hz / bp.x)) > 0.03) live_marker_hz_[b] = hz;
    }
  }

  // While the selected band's frequency tracks a Pitch group, ticks along
  // the bottom edge (above the Hz labels; the top holds the NOW readout) at the harmonics of 27.5 Hz (where the band's Freq reads
  // "x1 f0", "x2 f0", ...), numbered while there's room, so a dragged node
  // can be set on one.  The band's own harmonic, if it sits on one, is
  // drawn stronger.
  void DrawHarmonicTicks(iplug::igraphics::IGraphics& g, int band) {
    namespace ig = iplug::igraphics;
    if (!TracksPitch(values_, band)) return;
    const ig::IColor color = theme::BandColor(band);
    const double at = params_.bands[band].x / Tracker::kPitchRefHz;
    const long own = std::lround(at);
    const bool on_harmonic = std::abs(at - static_cast<double>(own)) < 0.01;
    constexpr float kMinTickGap = 3.f, kMinLabelGap = 16.f, kTickLen = 6.f,
                    kHzLabelH = 15.f;
    float last_tick = -1e9f, last_label = -1e9f;
    for (int n = 1;; ++n) {
      const double hz = n * Tracker::kPitchRefHz;
      if (hz > kMaxHz) break;
      const float x = FreqToX(hz);
      if (x - last_tick < kMinTickGap) break;  // Too dense to tell apart.
      last_tick = x;
      const bool own_tick = on_harmonic && n == own;
      const ig::IColor c = color.WithOpacity(own_tick ? 1.f : 0.55f);
      const float b = mRECT.B - kHzLabelH;
      g.DrawLine(c, x, b - kTickLen, x, b, nullptr, own_tick ? 2.f : 1.f);
      if (x - last_label >= kMinLabelGap) {
        last_label = x;
        const std::string label = std::to_string(n);
        g.DrawText(theme::Text(theme::kSmall, c, ig::EAlign::Center),
                   label.c_str(),
                   ig::IRECT(x - 8.f, b - kTickLen - 14.f, x + 8.f,
                             b - kTickLen));
      }
    }
  }

  // A thin line in the band's color at its live frequency, with a dot where
  // it meets the live curve and the band number at the top.
  void DrawLiveMarkers(iplug::igraphics::IGraphics& g) {
    namespace ig = iplug::igraphics;
    const std::vector<float>& total =
        any_dynamic_ ? live_curves_.total_db : static_.total_db;
    for (int b = 0; b < kNumBands; ++b) {
      const double hz = live_marker_hz_[b];
      if (hz < kMinHz || hz > kMaxHz) continue;
      const ig::IColor color = theme::BandColor(b);
      const float x = FreqToX(hz);
      g.DrawLine(color.WithOpacity(0.5f), x, mRECT.T + 12.f, x, mRECT.B);
      if (!total.empty()) {
        const double u = std::log(hz / kMinHz) / std::log(kMaxHz / kMinHz);
        const size_t i =
            std::min(total.size() - 1,
                     static_cast<size_t>(std::lround(u * (total.size() - 1))));
        g.FillCircle(color, x, DbToY(total[i]), 3.f);
      }
      const std::string label = std::to_string(b + 1);
      g.DrawText(theme::Text(theme::kSmall, color, ig::EAlign::Center),
                 label.c_str(),
                 ig::IRECT(x - 8.f, mRECT.T + 1.f, x + 8.f, mRECT.T + 12.f));
    }
  }

  void ComputeGroupGains() {
    // Silence (e.g. a BP band at its floor) counts as -60 dB, so opening it
    // reads +60 dB rather than an arbitrary huge number.
    constexpr float kFloorDb = -60.f;
    std::vector<float> delta(freqs_.size());
    for (int g = 0; g < kNumGroups; ++g) {
      if (!group_active_[g]) continue;
      std::fill(delta.begin(), delta.end(), 0.f);
      for (int b = 0; b < kNumBands; ++b) {
        const BandParams& bp = params_.bands[b];
        if (!SubscribesTo(bp, g) || bp.bypass) continue;
        const std::vector<float>& live = live_curves_.band_db[b];
        const std::vector<float>& still = static_.band_db[b];
        if (live.size() != delta.size() || still.size() != delta.size()) {
          continue;
        }
        for (size_t i = 0; i < delta.size(); ++i) {
          delta[i] +=
              std::max(live[i], kFloorDb) - std::max(still[i], kFloorDb);
        }
      }
      float extreme = 0.f;
      for (float d : delta) {
        if (std::abs(d) > std::abs(extreme)) extreme = d;
      }
      group_gain_db_[g] = extreme;
    }
  }

  float FreqToX(double hz) const {
    const double u = std::log(hz / kMinHz) / std::log(kMaxHz / kMinHz);
    return mRECT.L + static_cast<float>(u) * mRECT.W();
  }
  double XToFreq(float x) const {
    const double u = std::clamp((x - mRECT.L) / mRECT.W(), 0.f, 1.f);
    return kMinHz * std::pow(kMaxHz / kMinHz, u);
  }
  // Responses (curves, nodes) are drawn raised by the Output Gain, so the
  // curve shows the whole plug-in's gain; the grid isn't.
  float DbToY(double db) const {
    return GridY(db + params_.global.output_gain_db);
  }
  double YToDb(float y) const {
    return (mRECT.MH() - y) / (0.5 * mRECT.H()) * kRangeDb -
           params_.global.output_gain_db;
  }
  float GridY(double db) const {
    const double u = std::clamp(db, -kRangeDb * 1.2, kRangeDb * 1.2) / kRangeDb;
    return mRECT.MH() - static_cast<float>(u) * 0.5f * mRECT.H();
  }

  // LP and HP nodes drag Q vertically (as in Logic's Channel EQ): the node
  // sits at the curve's level at the cutoff, which is Q in dB (per cell at
  // 24 dB/oct, whose two cells share it).  6 dB/oct has no Q.
  static bool DragsQ(const BandParams& bp) {
    return (bp.type == BandType::kLp || bp.type == BandType::kHp) &&
           bp.option != static_cast<int>(FilterSlope::k6);
  }
  double QDbScale(int band) const {
    return IsCrossover(params_.bands[band].type, params_.bands[band].option)
               ? 40.0
               : 20.0;
  }

  std::vector<int> DragParams(int band) const {
    const int node_y = BandParamId(
        band, DragsQ(params_.bands[band]) ? BandField::kZ : BandField::kY);
    if (drag_dyn_ >= 0) {
      return {DynRangeId(band, drag_dyn_), DynOnId(band, drag_dyn_),
              BandParamId(band, BandField::kX), node_y};
    }
    if (drag_edge_ >= 0) {
      return {BandParamId(band, BandField::kX),
              BandParamId(band, BandField::kZ)};
    }
    return {BandParamId(band, BandField::kX), node_y};
  }

  // A Band Shelf's edges (Hz): the half-gain points of its two shelves.
  std::array<double, 2> ShelfEdges(int band) const {
    const BandParams& bp = params_.bands[band];
    const double h = std::exp2(0.5 * bp.z);
    return {bp.x / h, bp.x * h};
  }

  std::optional<iplug::igraphics::IVec2> EdgePosition(int band,
                                                      int side) const {
    if (freqs_.empty() || band < 0 ||
        params_.bands[band].type != BandType::kBandShelf) {
      return std::nullopt;
    }
    const double hz = std::clamp(ShelfEdges(band)[side], kMinHz, kMaxHz);
    return iplug::igraphics::IVec2(
        FreqToX(hz),
        DbToY(std::clamp(0.5 * params_.bands[band].y, -kRangeDb, kRangeDb)));
  }

  // 0 = low edge, 1 = high edge of the selected Band Shelf, or -1.
  int HitEdge(float x, float y) const {
    for (int side = 0; side < 2; ++side) {
      const auto e = EdgePosition(model_.SelectedBand(), side);
      if (e && std::abs(e->x - x) <= kEdgeHalfW + 3.f &&
          std::abs(e->y - y) <= kEdgeHalfH + 3.f) {
        return side;
      }
    }
    return -1;
  }

  void DragEdge() {
    const double min_ratio = std::exp2(kMinWidthOct);
    const double f = XToFreq(drag_x_);
    const double lo = drag_edge_ == 0 ? std::min(f, drag_fixed_hz_ / min_ratio)
                                      : drag_fixed_hz_;
    const double hi = drag_edge_ == 1 ? std::max(f, drag_fixed_hz_ * min_ratio)
                                      : drag_fixed_hz_;
    const BandType type = params_.bands[drag_band_].type;
    model_.SetEdit(
        BandParamId(drag_band_, BandField::kX),
        SlotFromPhysical(*SlotMappingFor(type, Slot::kX), std::sqrt(lo * hi)));
    model_.SetEdit(
        BandParamId(drag_band_, BandField::kZ),
        SlotFromPhysical(*SlotMappingFor(type, Slot::kZ), std::log2(hi / lo)));
  }

  int HitNode(float x, float y) const {
    // Topmost (highest index) first, but prefer the selected band.
    const int selected = model_.SelectedBand();
    auto hit = [&](int b) {
      const auto p = ShownNodePosition(b);
      return p && std::hypot(p->x - x, p->y - y) <= kNodeRadius + 3.f;
    };
    if (selected >= 0 && hit(selected)) return selected;
    for (int b = kNumBands - 1; b >= 0; --b) {
      if (hit(b)) return b;
    }
    return -1;
  }

  // The node under (x, y), else the nearest within reach.
  int NodeAt(float x, float y) const {
    if (const int b = HitNode(x, y); b >= 0) return b;
    const Pick p = NearestPick(x, y);
    return p.kind == Pick::kNode ? p.index : -1;
  }

  // What a click grabs: one of the selected band's Shelf edges or Dyn
  // handles, or a band's node.
  struct Pick {
    enum Kind { kNone, kEdge, kDyn, kNode };
    Kind kind = kNone;
    int index = -1;  // Edge side, Dyn slot, or band.
    bool operator==(const Pick& o) const {
      return kind == o.kind && index == o.index;
    }
  };
  struct Click {
    float x, y;
    Pick pick;
  };

  // The edge, then the Dyn handles, then the selected band's node, then the
  // topmost node.  Clicking again on the same spot without dragging takes
  // the next target under the pointer, so stacked nodes can all be reached;
  // that order is fixed (edges, handles, then nodes from the topmost), or
  // selecting each band in turn would bounce between two of them.
  Pick PickAt(float x, float y) const {
    if (!RepeatClick(x, y)) {
      if (const int e = HitEdge(x, y); e >= 0) return {Pick::kEdge, e};
      if (const int d = HitDynHandle(x, y); d >= 0) return {Pick::kDyn, d};
      const int b = HitNode(x, y);
      return b >= 0 ? Pick{Pick::kNode, b} : NearestPick(x, y);
    }
    std::vector<Pick> all;
    for (int side = 0; side < 2; ++side) {
      if (HitEdge(x, y) == side) all.push_back({Pick::kEdge, side});
    }
    for (int dyn = 0; dyn < 2; ++dyn) {
      const auto h = DynHandlePosition(model_.SelectedBand(), dyn);
      if (h && std::hypot(h->pos.x - x, h->pos.y - y) <=
                   (h->ring ? kNodeRadius : kTabRadius) + 3.f) {
        all.push_back({Pick::kDyn, dyn});
      }
    }
    for (int b = kNumBands - 1; b >= 0; --b) {
      const auto p = ShownNodePosition(b);
      if (p && std::hypot(p->x - x, p->y - y) <= kNodeRadius + 3.f) {
        all.push_back({Pick::kNode, b});
      }
    }
    if (all.empty()) return {};
    const auto it = std::find(all.begin(), all.end(), last_down_->pick);
    return it == all.end() || it + 1 == all.end() ? all.front() : *(it + 1);
  }
  // The nearest edge, Dyn handle or node within kGrabRadius, for a click
  // that isn't on any of them.
  Pick NearestPick(float x, float y) const {
    Pick best;
    float best_d = kGrabRadius;
    auto consider = [&](Pick p, float px, float py) {
      const float d = std::hypot(px - x, py - y);
      if (d <= best_d) {
        best_d = d;
        best = p;
      }
    };
    const int sel = model_.SelectedBand();
    for (int side = 0; side < 2; ++side) {
      if (const auto e = EdgePosition(sel, side)) {
        consider({Pick::kEdge, side}, e->x, e->y);
      }
    }
    for (int dyn = 0; dyn < 2; ++dyn) {
      if (const auto h = DynHandlePosition(sel, dyn)) {
        consider({Pick::kDyn, dyn}, h->pos.x, h->pos.y);
      }
    }
    for (int b = 0; b < kNumBands; ++b) {
      if (const auto n = ShownNodePosition(b)) {
        consider({Pick::kNode, b}, n->x, n->y);
      }
    }
    return best;
  }
  // A click where the last one was, with no drag since.
  bool RepeatClick(float x, float y) const {
    return last_down_ && last_down_->pick.kind != Pick::kNone &&
           std::hypot(last_down_->x - x, last_down_->y - y) <= 4.f;
  }

  // Where the band's node sits: its static settings with Global Scale
  // applied, so the node stays on the drawn curve.
  std::optional<iplug::igraphics::IVec2> NodePosition(int band) const {
    BandParams bp = params_.bands[band];
    bp.y *= GainScale(band);
    return NodePosition(band, bp);
  }

  // Where the node is drawn and grabbed: as NodePosition, but kept inside
  // the plot (e.g. a Notch's node, on its own curve at the notch depth).
  // Drags start from the true position, so grabbing it doesn't jump.
  std::optional<iplug::igraphics::IVec2> ShownNodePosition(
      int band, std::optional<BandParams> bp = std::nullopt) const {
    auto p = bp ? NodePosition(band, *bp) : NodePosition(band);
    if (p) {
      p->x = std::clamp(p->x, mRECT.L + kNodeRadius, mRECT.R - kNodeRadius);
      p->y = std::clamp(p->y, mRECT.T + kNodeRadius, mRECT.B - kNodeRadius);
    }
    return p;
  }

  double GainScale(int band) const {
    return GainScaleFor(params_.bands[band].type, params_.global.global_scale);
  }

  // The node of `band` with settings `bp` (e.g. moved by its dynamics).
  std::optional<iplug::igraphics::IVec2> NodePosition(
      int band, const BandParams& bp) const {
    if (freqs_.empty()) return std::nullopt;
    if (bp.type == BandType::kOff) return std::nullopt;
    double hz = BandCenterHz(bp);
    // A Gain band has no frequency: its node sits at its slot's default
    // frequency, clear of the other slots' default places.
    if (bp.type == BandType::kGain) {
      hz = SlotToPhysical(
          *SlotMappingFor(BandType::kPeak, Slot::kX),
          ParamTable()[BandParamId(band, BandField::kX)].default_value);
    }
    float y = DbToY(0.0);
    if (const auto m = SlotMappingFor(bp.type, Slot::kY)) {
      if (std::string(m->unit) == "dB") {
        y = DbToY(std::max(bp.y, -kRangeDb * 1.2));
      } else {
        y = mRECT.B -
            static_cast<float>(SlotFromPhysical(*m, bp.y)) * mRECT.H();
      }
    } else if (DragsQ(bp)) {
      y = DbToY(QDbScale(band) * std::log10(bp.z));
    } else {
      // Filters: sit on the band's own curve at the (static) cutoff, which
      // is about the same height wherever the cutoff is.
      const std::vector<float>& c = static_.band_db[band];
      const double cutoff = params_.bands[band].x;
      const size_t i = std::min(
          c.size() - 1, static_cast<size_t>(std::lround(
                            std::log(cutoff / kMinHz) /
                            std::log(kMaxHz / kMinHz) * (c.size() - 1))));
      y = DbToY(c.empty() ? 0.0 : c[i]);
    }
    return iplug::igraphics::IVec2(FreqToX(std::clamp(hz, kMinHz, kMaxHz)), y);
  }

  // The analyzer has its own scale: kSpectrumMinDb .. kSpectrumMaxDb dBFS.
  static constexpr float kSpectrumMinDb = -84.f;
  static constexpr float kSpectrumMaxDb = 6.f;

  float SpectrumToY(float db) const {
    const float u = std::clamp(
        (db - kSpectrumMinDb) / (kSpectrumMaxDb - kSpectrumMinDb), 0.f, 1.f);
    return mRECT.B - u * mRECT.H();
  }

  void DrawSpectrum(iplug::igraphics::IGraphics& g) {
    const bool pre = analyzer_mode_ == AnalyzerMode::kPre ||
                     analyzer_mode_ == AnalyzerMode::kPreAndPost;
    const bool post = analyzer_mode_ == AnalyzerMode::kPost ||
                      analyzer_mode_ == AnalyzerMode::kPreAndPost;
    if (pre && spectrum_pre_.size() == freqs_.size()) {
      g.PathClear();
      g.PathMoveTo(FreqToX(freqs_.front()), mRECT.B);
      for (size_t i = 0; i < freqs_.size(); ++i) {
        g.PathLineTo(FreqToX(freqs_[i]), SpectrumToY(spectrum_pre_[i]));
      }
      g.PathLineTo(FreqToX(freqs_.back()), mRECT.B);
      g.PathClose();
      g.PathFill(theme::kText.WithOpacity(0.08f));
    }
    if (post) {
      StrokeSpectrum(
          g, spectrum_post_,
          iplug::igraphics::IColor(255, 160, 200, 255).WithOpacity(0.45f));
    }
    StrokeSpectrum(g, spectrum_sc_, theme::kOn.WithOpacity(0.6f));
  }

  void StrokeSpectrum(iplug::igraphics::IGraphics& g,
                      const std::vector<float>& spectrum,
                      const iplug::igraphics::IColor& color) {
    if (spectrum.size() != freqs_.size()) return;
    g.PathClear();
    for (size_t i = 0; i < freqs_.size(); ++i) {
      const float x = FreqToX(freqs_[i]), y = SpectrumToY(spectrum[i]);
      if (i == 0) {
        g.PathMoveTo(x, y);
      } else {
        g.PathLineTo(x, y);
      }
    }
    g.PathStroke(color, 1.f);
  }

  void DrawGrid(iplug::igraphics::IGraphics& g) {
    namespace ig = iplug::igraphics;
    const ig::IText label =
        theme::Text(theme::kSmall, theme::kTextDim, ig::EAlign::Near);
    for (double hz : {20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0,
                      10000.0, 20000.0}) {
      const float x = FreqToX(hz);
      g.DrawLine(theme::kGrid, x, mRECT.T, x, mRECT.B);
      char buf[16];
      std::snprintf(buf, sizeof(buf), hz >= 1000.0 ? "%gk" : "%g",
                    hz >= 1000.0 ? hz / 1000.0 : hz);
      g.DrawText(label, buf, ig::IRECT(x + 2, mRECT.B - 14, x + 40, mRECT.B));
    }
    for (int db = -18; db <= 18; db += 6) {
      const float y = GridY(db);
      g.DrawLine(db == 0 ? theme::kGridStrong : theme::kGrid, mRECT.L, y,
                 mRECT.R, y);
      char buf[16];
      std::snprintf(buf, sizeof(buf), "%+d", db);
      if (y > mRECT.B - 16.f || y < mRECT.T + 12.f) continue;  // Clear of Hz.
      g.DrawText(label, db == 0 ? "0 dB" : buf,
                 ig::IRECT(mRECT.L + 3, y - 12, mRECT.L + 40, y));
    }
    g.DrawRect(theme::kBorder, mRECT);
  }

  // The curves only the settings move: each band's (the selected one
  // filled), a Match band's target, and the static and full-dynamics totals.
  void DrawStaticCurves(iplug::igraphics::IGraphics& g, int selected) {
    namespace ig = iplug::igraphics;
    DrawMatchTarget(g, selected);
    for (int b = 0; b < kNumBands; ++b) {
      const std::vector<float>& c = static_.band_db[b];
      if (c.empty()) continue;
      const bool bypassed = params_.bands[b].bypass;
      const ig::IColor color = theme::BandColor(b);
      if (b == selected && !bypassed) FillCurve(g, c, color.WithOpacity(0.18f));
      StrokeCurve(g, c, color.WithOpacity(bypassed ? 0.2f : 0.55f),
                  b == selected ? 1.5f : 1.f);
    }
    if (!static_.split_db.empty()) return;  // Drawn live.
    if (any_dynamic_) {
      StrokeCurve(g, ghost_.total_db, theme::kText.WithOpacity(0.25f), 1.f);
      StrokeCurve(g, static_.total_db, theme::kText.WithOpacity(0.5f), 1.f);
    } else {
      StrokeCurve(g, static_.total_db, theme::kText, 2.f);
    }
  }

  // The split output modes: the split side (bands 1-4) and the residual,
  // each dimmed when the output mode doesn't play it, with a key.
  void DrawSplitCurves(iplug::igraphics::IGraphics& g) {
    namespace ig = iplug::igraphics;
    const ChainResponse& c = any_dynamic_ ? live_curves_ : static_;
    const OutputMode mode = params_.global.output_mode;
    const float split_a = mode == OutputMode::kResidual ? 0.3f : 1.f;
    const float rest_a = mode == OutputMode::kSplit ? 0.3f : 1.f;
    StrokeCurve(g, c.residual_db, kResidualColor.WithOpacity(rest_a), 2.f);
    StrokeCurve(g, c.split_db, kSplitColor.WithOpacity(split_a), 2.f);
    const bool lr = mode == OutputMode::kSplitLr;
    const ig::IRECT key(mRECT.R - 190.f, mRECT.T + 6.f, mRECT.R - 8.f,
                        mRECT.T + 18.f);
    g.DrawText(theme::Text(theme::kSmall, kSplitColor.WithOpacity(split_a),
                           ig::EAlign::Near),
               lr ? "SPLIT 1-4 (L)" : "SPLIT 1-4", key);
    g.DrawText(theme::Text(theme::kSmall, kResidualColor.WithOpacity(rest_a),
                           ig::EAlign::Far),
               lr ? "RESIDUAL 5-8 (R)" : "RESIDUAL 5-8", key);
  }

  // A selected Match band's loaded target (scaled, shifted and capped as
  // set), as dots behind its fitted curve.
  void DrawMatchTarget(iplug::igraphics::IGraphics& g, int band) {
    if (band < 0 || band >= kNumBands) return;
    const BandParams& bp = params_.bands[band];
    const MatchCurve& curve = params_.match[band];
    if (bp.type != BandType::kMatch || !curve.loaded()) return;
    const double scale = bp.y * GainScale(band) / 100.0;
    const iplug::igraphics::IColor color =
        theme::BandColor(band).WithOpacity(bp.bypass ? 0.25f : 0.7f);
    for (int i = 0; i < kMatchBands; ++i) {
      const double hz = MatchBandHz(i) * bp.x;
      if (hz < kMinHz || hz > kMaxHz) continue;
      const double db = std::min(scale * curve.db[i], bp.z);
      const float y = DbToY(db);
      if (y < mRECT.T || y > mRECT.B) continue;
      g.FillCircle(color, FreqToX(hz), y, 1.5f);
    }
  }

  void StrokeCurve(iplug::igraphics::IGraphics& g, const std::vector<float>& c,
                   const iplug::igraphics::IColor& color, float thickness) {
    if (c.size() != freqs_.size()) return;
    g.PathClear();
    for (size_t i = 0; i < c.size(); ++i) {
      // Clipped, e.g. a silent split side.
      const float x = FreqToX(freqs_[i]),
                  y = std::clamp(DbToY(c[i]), mRECT.T, mRECT.B);
      if (i == 0) {
        g.PathMoveTo(x, y);
      } else {
        g.PathLineTo(x, y);
      }
    }
    g.PathStroke(color, thickness);
  }

  void FillCurve(iplug::igraphics::IGraphics& g, const std::vector<float>& c,
                 const iplug::igraphics::IColor& color) {
    if (c.size() != freqs_.size()) return;
    const float zero = DbToY(0.0);
    g.PathClear();
    g.PathMoveTo(FreqToX(freqs_.front()), zero);
    for (size_t i = 0; i < c.size(); ++i)
      g.PathLineTo(FreqToX(freqs_[i]), DbToY(c[i]));
    g.PathLineTo(FreqToX(freqs_.back()), zero);
    g.PathClose();
    g.PathFill(color);
  }

  EditorModel& model_;
  AnalyzerMode analyzer_mode_ = AnalyzerMode::kPreAndPost;
  iplug::igraphics::ILayerPtr grid_layer_, curves_layer_;
  bool curves_stale_ = true;
  int curves_selected_ = -2;  // The selection curves_layer_ shows.
  std::vector<float> spectrum_pre_, spectrum_post_, spectrum_sc_;
  ParamValues values_{};
  GroupControls live_{};
  LiveBands live_bands_{};
  MatchCurves match_{};
  double sample_rate_ = 0.0;
  EngineParams params_{};
  std::vector<double> freqs_;
  ChainResponse static_, ghost_, live_curves_;
  // The last Dyn-handle scroll: its parameter, the unsnapped value it
  // reached, and the value that was set.
  int wheel_id_ = -1;
  double wheel_raw_ = 0.0, wheel_set_ = 0.0;
  std::array<bool, kNumGroups> group_active_{};
  std::array<float, kNumGroups> group_gain_db_{};
  bool any_dynamic_ = false;
  std::array<double, kNumBands> live_marker_hz_{};  // 0: no marker.
  int drag_band_ = -1;
  int drag_edge_ = -1;  // Band Shelf edge being dragged: 0 = low, 1 = high.
  std::optional<Click> last_down_;  // The last click, until a drag.
  int drag_dyn_ = -1;   // Dyn Range being dragged: 0 = A, 1 = B.
  bool drag_dyn_off_ = false;  // Its assignment is off (not yet moved).
  double drag_range_ = 0.0;    // Its physical value.
  double drag_fixed_hz_ = 0.0;
  float drag_x_ = 0.f, drag_y_ = 0.f;
  // A group parameter Option-dragged up and down from a Dyn handle
  // (Threshold or Rise):
  // its ID, unsnapped plain value and weight in T_eff.
  int drag_group_id_ = -1;
  double drag_group_plain_ = 0.0, drag_group_weight_ = 1.0;
  // And its Attack, dragged sideways at the same time.
  int drag_attack_id_ = -1;
  double drag_attack_plain_ = 0.0;
  // The value readout beside the pointer: while dragging, for a moment after
  // a scroll, and a hint while hovering a Dyn handle.
  std::string readout_;
  float readout_x_ = 0.f, readout_y_ = 0.f;
  std::chrono::steady_clock::time_point readout_until_{};
  bool readout_held_ = false;  // Until the drag or hover ends.
  bool hint_shown_ = false;    // The readout is a Dyn handle's hint.
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_UI_EQ_GRAPH_H_
