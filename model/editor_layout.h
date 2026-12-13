#ifndef ALLSTOPSEQ_MODEL_EDITOR_LAYOUT_H_
#define ALLSTOPSEQ_MODEL_EDITOR_LAYOUT_H_

#include <array>
#include <vector>

namespace eeq {

// Responsive editor geometry (ABOUT.md section 4), kept free of the UI
// framework so it can be tested.  The editor positions its controls from
// these rectangles and hides what a tier leaves out.

struct Rect {
  float l = 0.f, t = 0.f, r = 0.f, b = 0.f;

  float w() const { return r - l; }
  float h() const { return b - t; }
  bool empty() const { return w() <= 0.f || h() <= 0.f; }
  bool Contains(const Rect& o) const {
    return o.l >= l - 0.01f && o.r <= r + 0.01f && o.t >= t - 0.01f &&
           o.b <= b + 0.01f;
  }
  bool Overlaps(const Rect& o) const {
    return o.l < r && l < o.r && o.t < b && t < o.b;
  }
};

// What the window shows, from largest to smallest.  A window is in the
// smaller of its width and height tiers.
enum class LayoutTier {
  kMinimum,  // The EQ graph and meters.
  kSmall,    // Plus the band ribbon and preset name.
  kCompact,  // Plus the band strip; dynamics in a drawer.
  kFull,     // Everything, with the dynamics panel docked at the right.
};

inline constexpr int kDefaultEditorWidth = 900;
inline constexpr int kDefaultEditorHeight = 522;
inline constexpr int kMinEditorWidth = 360;
inline constexpr int kMinEditorHeight = 220;
inline constexpr int kMaxEditorWidth = 2000;
inline constexpr int kMaxEditorHeight = 1300;

LayoutTier TierFor(float width, float height);

// The selected band's strip under the graph: the Dyn A and Dyn B assignment
// cards on the left, then the band's type and routing and three dials.
struct StripLayout {
  Rect shape;  // Panel holding the info column and the dials.
  Rect info;
  std::array<Rect, 3> dials;
  std::array<Rect, 2> cards;
  bool compact = false;  // Fewer rows in the info column and cards.
};

struct EditorLayout {
  LayoutTier tier = LayoutTier::kFull;
  float width = 0.f, height = 0.f;

  bool show_top = false;
  Rect ribbon, preset;
  bool ribbon_power = false;  // Bypass dots in the ribbon cells.
  bool preset_undo = false;   // Undo/Redo beside the preset name.

  Rect graph;
  bool show_meters = false;
  Rect in_meter, out_meter;

  bool show_strip = false;
  StripLayout strip;

  bool show_footer = false;
  Rect footer;

  // The dynamics panel at the left: docked (full tier) or a drawer over the
  // EQ (compact tier, while open) beside a tab at the left edge.
  bool show_panel = false;
  bool panel_overlay = false;
  Rect panel;
  bool show_drawer_tab = false;
  Rect drawer_tab;
};

EditorLayout ComputeEditorLayout(float width, float height, bool drawer_open);

// Touch-sized controls: a row of fields or buttons is kRowHeight tall,
// kRowPitch apart (shared by the panel, the band strip and the footer).
inline constexpr float kRowHeight = 30.f;
inline constexpr float kRowPitch = 34.f;

// The dynamics panel's contents: the routing map thumbnail, the group tabs
// and the selected group's summary, an optional warning, the page tabs
// (Source, Trigger, Detector), then the page: its fields in two columns,
// right under the tabs so they stay put from page to page, and the
// detector scope below them when the page wants one and there is room.
inline constexpr float kGroupTabsHeight = 56.f;
inline constexpr float kPageTabsHeight = 30.f;
inline constexpr float kThumbnailScale = 0.55f;  // The map's heads and lines.
inline constexpr float kThumbnailMaxRow = 24.f;  // A tall panel's thumbnail.

enum class ScopeWant {
  kNone,
  kIfRoom,  // Only if it fits at a useful height under the page's fields.
  kFirst,   // The page is mostly the scope.
};

struct PanelLayout {
  // The routing map's thumbnail, or a one-row button for the full map when
  // the page wouldn't fit under the thumbnail.
  bool map_thumbnail = true;
  Rect map;
  float map_row = 18.f;  // Height of one group's row in the map.
  Rect header;           // The group tabs (kGroupTabsHeight).
  bool show_warning = false;
  Rect warning;
  Rect pages;  // The page tabs.
  bool show_scope = false;
  Rect scope;
  bool show_sc_meter = false;
  Rect sc_meter;
  std::vector<Rect> cells;  // Row-major, two per row; those that fit.
};

// Map geometry shared by the layout and the routing map control (at scale
// 1): source labels on top, a row per group, then the bands' ports and
// icons.
inline constexpr int kNumMapGroups = 4;
inline constexpr float kMapTopHeight = 21.f;
inline constexpr float kMapBottomHeight = 28.f;
inline constexpr float kMapMinRow = 18.f;
inline constexpr float kMapMaxRow = 20.f;
// The map's height with rows `row` tall, its fixed parts at `scale`.
float MapHeight(float row, float scale = 1.f);

// `rows`: the page's rows of fields.
PanelLayout ComputePanelLayout(const Rect& panel, int rows, ScopeWant scope,
                               bool warning, bool sc_meter);

}  // namespace eeq

#endif  // ALLSTOPSEQ_MODEL_EDITOR_LAYOUT_H_
