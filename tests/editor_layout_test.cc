#include "model/editor_layout.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <vector>

namespace eeq::test {
namespace {

std::vector<Rect> Shown(const EditorLayout& L) {
  std::vector<Rect> r = {L.graph};
  if (L.show_top) r.insert(r.end(), {L.ribbon, L.preset});
  if (L.show_meters) r.insert(r.end(), {L.in_meter, L.out_meter});
  if (L.show_strip) {
    r.insert(r.end(), {L.strip.shape, L.strip.cards[0], L.strip.cards[1]});
  }
  if (L.show_footer) r.push_back(L.footer);
  if (L.show_drawer_tab) r.push_back(L.drawer_tab);
  if (L.show_panel && !L.panel_overlay) r.push_back(L.panel);
  return r;
}

}  // namespace

TEST_CASE("Layout tiers follow the window size", "[layout]") {
  REQUIRE(TierFor(1200, 720) == LayoutTier::kFull);
  REQUIRE(TierFor(kDefaultEditorWidth, kDefaultEditorHeight) ==
          LayoutTier::kFull);
  REQUIRE(TierFor(880, 480) == LayoutTier::kFull);
  REQUIRE(TierFor(720, 440) == LayoutTier::kCompact);
  REQUIRE(TierFor(1200, 440) == LayoutTier::kCompact);  // Height limits.
  REQUIRE(TierFor(520, 320) == LayoutTier::kSmall);
  REQUIRE(TierFor(360, 220) == LayoutTier::kMinimum);
  REQUIRE(TierFor(1600, 250) == LayoutTier::kMinimum);
}

TEST_CASE("Layout regions fit the window without overlapping", "[layout]") {
  for (float w = kMinEditorWidth; w <= kMaxEditorWidth; w += 37.f) {
    for (float h = kMinEditorHeight; h <= kMaxEditorHeight; h += 29.f) {
      for (const bool drawer : {false, true}) {
        const EditorLayout L = ComputeEditorLayout(w, h, drawer);
        const Rect window = {0, 0, w, h};
        const std::vector<Rect> shown = Shown(L);
        INFO("size " << w << " x " << h);
        REQUIRE(L.graph.w() >= 100.f);
        REQUIRE(L.graph.h() >= 100.f);
        for (size_t i = 0; i < shown.size(); ++i) {
          REQUIRE(!shown[i].empty());
          REQUIRE(window.Contains(shown[i]));
          for (size_t j = i + 1; j < shown.size(); ++j) {
            INFO("regions " << i << " and " << j);
            REQUIRE(!shown[i].Overlaps(shown[j]));
          }
        }
        if (L.show_strip) {
          for (const Rect& d : L.strip.dials) {
            REQUIRE(d.w() >= 30.f);
            REQUIRE(L.strip.shape.Contains(d));
          }
          REQUIRE(L.strip.shape.Contains(L.strip.info));
        }
        if (L.show_panel && L.panel_overlay) {
          REQUIRE(window.Contains(L.panel));
          REQUIRE(!L.panel.Overlaps(L.drawer_tab));
        }
      }
    }
  }
}

TEST_CASE("Tiers drop features as the window shrinks", "[layout]") {
  const EditorLayout full = ComputeEditorLayout(1200, 720, false);
  REQUIRE(full.show_panel);
  REQUIRE(!full.panel_overlay);
  REQUIRE(full.show_footer);
  const EditorLayout compact = ComputeEditorLayout(720, 440, false);
  REQUIRE(!compact.show_panel);
  REQUIRE(compact.show_drawer_tab);
  REQUIRE(compact.show_strip);
  REQUIRE(!compact.show_footer);
  REQUIRE(ComputeEditorLayout(720, 440, true).show_panel);
  const EditorLayout small_tier = ComputeEditorLayout(520, 320, false);
  REQUIRE(small_tier.show_top);
  REQUIRE(!small_tier.show_strip);
  REQUIRE(small_tier.show_meters);
  // The ribbon spans the graph; the dynamics are left of the EQ.
  REQUIRE(full.ribbon.l == full.graph.l);
  REQUIRE(full.ribbon.r == full.graph.r);
  REQUIRE(full.panel.r < full.in_meter.l);
  REQUIRE(compact.drawer_tab.r < compact.in_meter.l);
  const EditorLayout minimum = ComputeEditorLayout(360, 220, false);
  REQUIRE(!minimum.show_top);
  REQUIRE(minimum.show_meters);  // Never lose the meters.
  REQUIRE(minimum.graph.w() > 260.f);
}

TEST_CASE("The dynamics panel stacks the map, tabs and a page", "[layout]") {
  // From the compact drawer's shortest (380 pt window) up.
  for (float h = 330.f; h <= 1200.f; h += 13.f) {
    for (const int rows : {2, 5}) {
      for (const ScopeWant want :
           {ScopeWant::kNone, ScopeWant::kIfRoom, ScopeWant::kFirst}) {
        const Rect panel = {0, 0, 300, h};
        const PanelLayout P = ComputePanelLayout(panel, rows, want, true, true);
        INFO("height " << h << " rows " << rows);
        REQUIRE(P.map_row >= kMapMinRow * kThumbnailScale);
        REQUIRE(P.map_row <= kThumbnailMaxRow);
        REQUIRE(P.header.t >= P.map.b);
        if (!P.map_thumbnail) REQUIRE(P.map.h() == kRowHeight);
        if (h >= 600.f) REQUIRE(P.map_thumbnail);
        REQUIRE(P.warning.t >= P.header.b);
        REQUIRE(P.pages.t >= P.warning.b);
        // Every row fits from a panel the compact drawer's height up,
        // starting right under the page tabs whatever the page.
        REQUIRE(P.cells.size() == 2u * rows);
        REQUIRE(P.cells.front().t >= P.pages.b);
        REQUIRE(P.cells.front().t <= P.pages.b + 8.f);
        float bottom = P.pages.b;
        for (const Rect& c : P.cells) {
          REQUIRE(c.b <= h);
          REQUIRE(c.h() >= 28.f);  // Touch-sized.
          bottom = std::max(bottom, c.b);
        }
        if (P.show_scope) {  // Under the fields.
          REQUIRE(P.scope.t >= bottom);
          REQUIRE(P.scope.b <= h);
          REQUIRE(P.scope.h() >= 60.f);
        }
        REQUIRE((want != ScopeWant::kNone || !P.show_scope));
        if (P.show_sc_meter) REQUIRE(P.sc_meter.b <= h);
      }
    }
  }
  // A page that wants the scope gets it at the default size.
  const PanelLayout detector =
      ComputePanelLayout({0, 0, 290, 460}, 2, ScopeWant::kFirst, false, false);
  REQUIRE(detector.show_scope);
  REQUIRE(detector.scope.h() >= 120.f);
}

}  // namespace eeq::test
