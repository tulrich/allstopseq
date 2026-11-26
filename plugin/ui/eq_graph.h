#ifndef EVERYTHINGEQ_PLUGIN_UI_EQ_GRAPH_H_
#define EVERYTHINGEQ_PLUGIN_UI_EQ_GRAPH_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

#include "IControl.h"
#include "dsp/bands/band_design.h"
#include "dsp/bands/band_processor.h"
#include "dsp/bands/match.h"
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
  // Below this |Global Scale|, dragging a node doesn't change its gain.
  static constexpr double kMinDragGainScale = 0.05;

  EqGraph(const iplug::igraphics::IRECT& bounds, EditorModel& model)
      : IControl(bounds), model_(model) {}

  void OnResize() override { freqs_.clear(); }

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
    analyzer_mode_ = mode;
    spectrum_pre_ = pre;
    spectrum_post_ = post;
    spectrum_sc_ = sc;
    SetDirty(false);
  }

  // Called from the plugin's idle loop.
  void Refresh() {
    const ParamValues v = model_.Values();
    const GroupControls live = model_.LiveControls();
    const LiveBands bands = model_.LiveBandState();
    const MatchCurves match = model_.Match();
    const int points = std::max(32, static_cast<int>(mRECT.W() / 2.f));
    const bool changed = v != values_ || live != live_ ||
                         bands != live_bands_ || !(match == match_) ||
                         freqs_.size() != static_cast<size_t>(points) ||
                         model_.SampleRate() != sample_rate_;
    if (!changed) return;
    values_ = v;
    live_ = live;
    live_bands_ = bands;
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
      ComputeChainResponse(params_, live_, sample_rate_, freqs_, live_curves_,
                           &live_bands_);
      ComputeGroupGains();
    }
    ComputeLiveMarkers();
    SetDirty(false);
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    g.FillRect(theme::kBackground, mRECT);
    DrawGrid(g);
    if (freqs_.empty()) return;  // Not refreshed yet.
    DrawSpectrum(g);

    const int selected = model_.SelectedBand();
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
    if (!static_.split_db.empty()) {
      DrawSplitCurves(g);
    } else if (any_dynamic_) {
      StrokeCurve(g, ghost_.total_db, theme::kText.WithOpacity(0.25f), 1.f);
      StrokeCurve(g, static_.total_db, theme::kText.WithOpacity(0.5f), 1.f);
      StrokeCurve(g, live_curves_.total_db, theme::kAccent, 2.f);
    } else {
      StrokeCurve(g, static_.total_db, theme::kText, 2.f);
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
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    drag_edge_ = HitEdge(x, y);
    if (drag_edge_ >= 0) {
      drag_band_ = model_.SelectedBand();
      const std::array<double, 2> edges = ShelfEdges(drag_band_);
      drag_x_ = FreqToX(edges[drag_edge_]);
      drag_fixed_hz_ = edges[1 - drag_edge_];
      for (int id : DragParams(drag_band_)) model_.BeginEdit(id);
      return;
    }
    drag_dyn_ = HitDynHandle(x, y);
    drag_band_ = drag_dyn_ >= 0 ? model_.SelectedBand() : HitNode(x, y);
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
      SetDirty(false);
      return;
    }
    for (int id : DragParams(drag_band_)) model_.BeginEdit(id);
    SetDirty(false);
  }

  void OnMouseDrag(float x, float y, float dx, float dy,
                   const iplug::igraphics::IMouseMod& mod) override {
    if (drag_band_ < 0) return;
    const float gear = mod.S ? 0.1f : 1.f;
    drag_x_ += dx * gear;
    drag_y_ += dy * gear;
    if (drag_dyn_ >= 0) {
      DragDynRange(dx * gear, dy * gear);
      Refresh();
      return;
    }
    if (drag_edge_ >= 0) {
      DragEdge();
      Refresh();
      return;
    }
    DragNodeX(dx * gear);
    DragNodeY(dy * gear);
    Refresh();
  }

  void OnMouseUp(float x, float y,
                 const iplug::igraphics::IMouseMod& mod) override {
    if (drag_band_ < 0) return;
    for (int id : DragParams(drag_band_)) model_.EndEdit(id);
    drag_band_ = -1;
    drag_edge_ = -1;
    drag_dyn_ = -1;
    SetDirty(false);
  }

  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod,
                    float d) override {
    int band = HitNode(x, y);
    if (band < 0) band = model_.SelectedBand();
    if (band < 0 || !SlotMappingFor(params_.bands[band].type, Slot::kZ)) {
      return;
    }
    const int z_id = BandParamId(band, BandField::kZ);
    const double step = mod.S ? 0.002 : 0.02;
    model_.SetValueGesture(z_id,
                           std::clamp(values_[z_id] + d * step, 0.0, 1.0));
    Refresh();
  }

  // Double-clicking a node turns its band on or off (Bypass), as in
  // FabFilter Pro-Q; elsewhere it does nothing (not IControl's reset).
  void OnMouseDblClick(float x, float y,
                       const iplug::igraphics::IMouseMod&) override {
    const int band = HitNode(x, y);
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
  // `dx` is the step, for slots that move relatively.
  void DragNodeX(float dx) {
    const BandParams& bp = params_.bands[drag_band_];
    const int x_id = BandParamId(drag_band_, BandField::kX);
    if (const auto m = SlotMappingFor(bp.type, Slot::kX)) {
      if (std::string(m->unit) == "Hz") {
        model_.SetEdit(x_id, SlotFromPhysical(*m, XToFreq(drag_x_)));
      } else {  // Vowel morph: full width = full range.
        model_.SetEdit(x_id,
                       std::clamp(values_[x_id] + dx / mRECT.W(), 0.0, 1.0));
      }
    }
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
        DragNodeX(dx);
        break;
      case DynTarget::kFreq:
        drag_range_ += dx * oct_per_px;
        DragNodeY(dy);
        break;
      case DynTarget::kShape: {
        // Full height = the full Amount range.
        const SlotMapping m = DynRangeMapping(target);
        drag_range_ -= dy / mRECT.H() * (m.max - m.min);
        DragNodeX(dx);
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
  std::vector<float> spectrum_pre_, spectrum_post_, spectrum_sc_;
  ParamValues values_{};
  GroupControls live_{};
  LiveBands live_bands_{};
  MatchCurves match_{};
  double sample_rate_ = 0.0;
  EngineParams params_{};
  std::vector<double> freqs_;
  ChainResponse static_, ghost_, live_curves_;
  std::array<bool, kNumGroups> group_active_{};
  std::array<float, kNumGroups> group_gain_db_{};
  bool any_dynamic_ = false;
  std::array<double, kNumBands> live_marker_hz_{};  // 0: no marker.
  int drag_band_ = -1;
  int drag_edge_ = -1;  // Band Shelf edge being dragged: 0 = low, 1 = high.
  int drag_dyn_ = -1;   // Dyn Range being dragged: 0 = A, 1 = B.
  bool drag_dyn_off_ = false;  // Its assignment is off (not yet moved).
  double drag_range_ = 0.0;    // Its physical value.
  double drag_fixed_hz_ = 0.0;
  float drag_x_ = 0.f, drag_y_ = 0.f;
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_PLUGIN_UI_EQ_GRAPH_H_
