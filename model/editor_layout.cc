#include "model/editor_layout.h"

#include <algorithm>

namespace eeq {
namespace {

constexpr float kPad = 8.f;
constexpr float kGap = 4.f;
constexpr float kFooterHeight = kRowHeight + 8.f;  // One row of buttons.
constexpr float kDrawerTabWidth = 22.f;
constexpr float kGripClearance = 14.f;  // The resize grip in the corner.

// Panel rows.
constexpr float kWarningHeight = 14.f;
constexpr float kScopeHeight = 60.f;
constexpr float kMaxScopeHeight = 260.f;
constexpr float kScMeterWidth = 22.f;

Rect Box(float l, float t, float w, float h) { return {l, t, l + w, t + h}; }

StripLayout ComputeStrip(const Rect& r, bool full) {
  StripLayout s;
  s.compact = !full;
  const float card_w =
      full ? std::clamp((r.w() - 330.f) / 2.f, 132.f, 196.f) : 132.f;
  // The Dyn cards at the left, beside the dynamics panel (signal flows left
  // to right: the group feeds the band), then the band's own controls.
  s.cards[0] = {r.l, r.t, r.l + card_w, r.b};
  s.cards[1] = {s.cards[0].r + kPad, r.t, s.cards[0].r + kPad + card_w, r.b};
  s.shape = {s.cards[1].r + kPad, r.t, r.r, r.b};
  const Rect inner = {s.shape.l + kPad, s.shape.t + kPad, s.shape.r - kPad,
                      s.shape.b - kPad};
  // The dials keep room for their values; the info column gives way.
  const float info_w =
      full ? std::clamp(inner.w() - 10.f - 3.f * 62.f, 126.f, 150.f) : 126.f;
  s.info = {inner.l, inner.t, inner.l + info_w, inner.b};
  const float dials_l = s.info.r + 10.f;
  const float dial_w = std::max(0.f, (inner.r - dials_l) / 3.f);
  for (int i = 0; i < 3; ++i) {
    s.dials[i] = {dials_l + i * dial_w, inner.t, dials_l + (i + 1) * dial_w,
                  inner.b};
  }
  return s;
}

// The input meter left of the graph and the output meter right of it, in
// every tier (the Output Gain handle is on the graph's right edge).  Returns
// what's left for the graph.
Rect PlaceMeters(Rect area, bool full, EditorLayout& L) {
  L.show_meters = true;
  const float meter_w = full ? 28.f : 22.f;
  L.in_meter = {area.l, area.t, area.l + meter_w, area.b};
  L.out_meter = {area.r - meter_w, area.t, area.r, area.b};
  area.l = L.in_meter.r + kGap;
  area.r = L.out_meter.l - kGap;
  return area;
}

}  // namespace

LayoutTier TierFor(float width, float height) {
  const int w = width >= 880.f   ? 3
                : width >= 600.f ? 2
                : width >= 420.f ? 1
                                 : 0;
  const int h = height >= 480.f   ? 3
                : height >= 380.f ? 2
                : height >= 260.f ? 1
                                  : 0;
  return static_cast<LayoutTier>(std::min(w, h));
}

EditorLayout ComputeEditorLayout(float width, float height, bool drawer_open) {
  EditorLayout L;
  L.width = width;
  L.height = height;
  L.tier = TierFor(width, height);
  const int tier = static_cast<int>(L.tier);
  const bool full = L.tier == LayoutTier::kFull;
  const bool compact = L.tier == LayoutTier::kCompact;

  if (L.tier == LayoutTier::kMinimum) {
    L.graph = PlaceMeters({kGap, kGap, width - kGap, height - kGap}, false, L);
    L.out_meter.b -= kGripClearance;
    return L;
  }

  L.show_top = true;
  const float top_h = full ? 34.f : compact ? 32.f : 28.f;
  const float body_t = kPad + top_h + kPad;
  const float body_b = height - kPad;
  L.ribbon_power = tier >= 2;
  L.preset_undo = tier >= 2;

  // Signal flow runs left to right: the dynamics panel (docked, or a drawer
  // behind a tab) on the left, the EQ column on the right.
  Rect eq;
  if (full) {
    const float panel_w = std::clamp(width * 0.29f, 280.f, 350.f);
    L.show_panel = true;
    L.panel = {kPad, body_t, kPad + panel_w, body_b};
    L.preset = {kPad, kPad, L.panel.r, kPad + top_h};
    eq = {L.panel.r + kPad, body_t, width - kPad, body_b};
  } else if (compact) {
    L.show_drawer_tab = true;
    L.drawer_tab = {kPad, body_t, kPad + kDrawerTabWidth, body_b};
    L.show_panel = drawer_open;
    L.panel_overlay = true;
    const float panel_w = std::min(320.f, width - 80.f);
    L.panel = {L.drawer_tab.r + 6.f, body_t, L.drawer_tab.r + 6.f + panel_w,
               body_b};
    L.preset = {kPad, kPad, kPad + 270.f, kPad + top_h};
    eq = {L.drawer_tab.r + 6.f, body_t, width - kPad, body_b};
  } else {
    L.preset = {kPad, kPad, kPad + 150.f, kPad + top_h};
    eq = {kPad, body_t, width - kPad, body_b};
  }

  float graph_b = eq.b;
  if (full) {
    L.show_footer = true;
    L.footer = {eq.l, eq.b - kFooterHeight, eq.r, eq.b};
    graph_b = L.footer.t - kPad;
  }
  if (tier >= 2) {
    L.show_strip = true;
    // Title and Type, Chan and Option rows (Type and Option in compact).
    const float strip_h = full ? (height >= 700.f ? 162.f : 150.f) : 120.f;
    const Rect strip = {eq.l, graph_b - strip_h, eq.r, graph_b};
    L.strip = ComputeStrip(strip, full);
    graph_b = strip.t - kPad;
  }
  L.graph = PlaceMeters({eq.l, eq.t, eq.r, graph_b}, full, L);
  if (tier < 2) L.out_meter.b -= kGripClearance;  // It reaches the window corner.
  // The ribbon spans the graph, so each band's cell sits over its curve's
  // part of the window (beside the preset name when they'd collide).
  L.ribbon = {std::max(L.graph.l, L.preset.r + kPad), kPad, L.graph.r,
              kPad + top_h};
  return L;
}

float MapHeight(float row, float scale) {
  return (kMapTopHeight + kMapBottomHeight) * scale + kNumMapGroups * row;
}

PanelLayout ComputePanelLayout(const Rect& panel, int rows, ScopeWant scope,
                               bool warning, bool sc_meter) {
  PanelLayout P;
  const Rect inner = {panel.l + kPad, panel.t + kPad, panel.r - kPad,
                      panel.b - kPad};
  float y = inner.t;
  // The thumbnail takes about a sixth of the panel, unless the page's
  // rows wouldn't fit under it.
  P.map_row = std::clamp((inner.h() * 0.16f - MapHeight(0.f, kThumbnailScale)) /
                             kNumMapGroups,
                         kMapMinRow * kThumbnailScale, kThumbnailMaxRow);
  const float below = kGap + kGroupTabsHeight + kGap +
                      (warning ? kWarningHeight + 2.f : 0.f) + kPageTabsHeight +
                      6.f + rows * kRowPitch - (kRowPitch - kRowHeight);
  P.map_thumbnail =
      MapHeight(P.map_row, kThumbnailScale) + below <= inner.h();
  P.map = Box(inner.l, y, inner.w(),
              P.map_thumbnail ? MapHeight(P.map_row, kThumbnailScale)
                              : kRowHeight);
  y = P.map.b + kGap;

  P.header = Box(inner.l, y, inner.w(), kGroupTabsHeight);
  y += kGroupTabsHeight + kGap;
  P.show_warning = warning;
  if (warning) {
    P.warning = Box(inner.l, y, inner.w(), kWarningHeight);
    y += kWarningHeight + 2.f;
  }
  P.pages = Box(inner.l, y, inner.w(), kPageTabsHeight);
  y += kPageTabsHeight + 6.f;

  // The page: the fields right under the tabs (so they stay put from page
  // to page), then the scope below them when it wants one and fits.
  const int fit = std::clamp(
      static_cast<int>((inner.b - y + (kRowPitch - kRowHeight)) / kRowPitch), 0,
      rows);
  P.show_sc_meter = sc_meter && fit >= 2;
  const float fields_r =
      P.show_sc_meter ? inner.r - kScMeterWidth - kGap : inner.r;
  if (P.show_sc_meter) {
    P.sc_meter = {inner.r - kScMeterWidth, y, inner.r,
                  y + fit * kRowPitch - (kRowPitch - kRowHeight)};
  }
  const float col_w = (fields_r - inner.l - kPad) / 2.f;
  for (int row = 0; row < fit; ++row) {
    for (int col = 0; col < 2; ++col) {
      P.cells.push_back(Box(inner.l + col * (col_w + kPad), y + row * kRowPitch,
                            col_w, kRowHeight));
    }
  }
  y += fit * kRowPitch - (kRowPitch - kRowHeight) + 6.f;
  const float spare = inner.b - y;
  const float min_scope = scope == ScopeWant::kFirst ? kScopeHeight : 64.f;
  if (scope != ScopeWant::kNone && spare >= min_scope) {
    P.show_scope = true;
    P.scope = Box(inner.l, y, inner.w(), std::min(spare, kMaxScopeHeight));
  }
  return P;
}

}  // namespace eeq
