#ifndef ALLSTOPSEQ_PLUGIN_UI_EDITOR_H_
#define ALLSTOPSEQ_PLUGIN_UI_EDITOR_H_

#include <array>
#include <chrono>
#include <map>
#include <string>
#include <vector>

#include "IControls.h"
#include "model/editor_layout.h"
#include "model/match_curve.h"
#include "model/spectrum_analyzer.h"
#include "plugin/ui/detector_scope.h"
#include "plugin/ui/editor_model.h"

namespace eeq {

class AlertIcon;
class BandRibbon;
class CardPanel;
class DrawerTab;
class EqGraph;
class GainHandle;
class GroupTabs;
class HelpOverlay;
class Overlay;
class LevelMeter;
class MiniLabel;
class Panel;
class ParamField;
class PresetBar;
class RoutingMap;
class PageTabs;
class MenuButton;
class StripPanel;
class TextButton;

// Per-frame data from the plugin to the editor.
struct EditorIdleData {
  std::array<float, 6> peaks{};  // In L/R, SC L/R, out L/R (linear).
  bool transport_started = false;
  std::array<bool, 4> in_connected{};
  std::array<bool, 2> out_connected{};
  bool layout_changed = false;
  int latency_samples = 0;
};

// Builds the plugin UI (ABOUT.md section 4) and keeps it in sync.  Owned by
// the plugin while the editor window is open; UI thread only.  All controls
// are owned by IGraphics.  The layout is responsive: Layout() positions the
// controls for the window's size tier (model/editor_layout.h) and hides
// what the tier leaves out.
class Editor {
 public:
  Editor(iplug::igraphics::IGraphics& graphics, EditorModel& model);

  void Idle(const EditorIdleData& data);
  // Lays the controls out for the window's current size.
  void Layout();

  // Band copy/paste (also Command-C / Command-V): copies the edited band,
  // pastes onto the selected bands.  Return whether they did anything.
  bool CopySelectedBand();
  bool PasteToSelection();

  int selected_group() const { return selected_group_; }
  void SelectGroup(int group);
  // Called by the model when the selected band changes.
  void OnBandSelected(int band);
  // A Dyn card (0 = A, 1 = B) is being worked: select its group.
  void OnCardTouched(int slot);

 private:
  // A Dyn A / Dyn B assignment card under the graph.
  struct Card {
    CardPanel* panel = nullptr;
    ParamField* group = nullptr;
    ParamField* target_menu = nullptr;
    ParamField* range_dial = nullptr;   // Full tier, when tall enough.
    ParamField* range_field = nullptr;  // Otherwise.
    ParamField* makeup = nullptr;       // Card A only, placed in either.
    ParamField* makeup_dial = nullptr;
    TextButton* disconnect = nullptr;
    TextButton* connect = nullptr;
    // Whether the assignment can work, beside the title (D25).
    AlertIcon* alert = nullptr;
  };

  void BuildTop();
  void BuildGraphArea();
  void BuildStrip();
  void BuildFooter();
  void BuildPanel();
  void BuildRoutingOverlay();
  void SetRoutingOpen(bool open);
  void LayoutRoutingOverlay();
  void BuildSettings();
  void SetSettingsOpen(bool open);
  void LayoutSettings();
  void BuildHelp();
  void SetHelpMode(bool on);
  ParamField* AddBandField(BandField f, const char* label, float label_width,
                           int style);

  void LayoutStrip();
  void LayoutCards(const ParamValues& v, bool force);
  void LayoutPanel(const ParamValues& v, bool force);
  void LayoutFooter();
  void SelectPage(int page);
  void PasteBands(int section, const std::vector<int>& bands);
  void Connect(int slot);

  void UpdateBandEditor(const ParamValues& v);
  // A Match band shows its curve where other types show their Option.
  void PlaceOptionRow(BandType type);
  // Asks for a curve file and loads it into `band` (PLAN.md Phase 2 item
  // 11).
  void LoadCurve(int band);
  // Learning a Match curve from the audio, while the editor is open: from
  // Sidechain (the sidechain is the reference, the input the source, both
  // at once), or in two steps, Reference (the input's spectrum, held for
  // any All Stops EQ in the process) then Source (the input against it).
  // The band's curve follows each second of Sidechain or Source learning.
  enum class Learn { kOff, kSidechain, kReference, kSource };
  void StartLearn(Learn mode, int band);
  void UpdateLearn(bool final);
  // Stops learning, keeping what was learned or putting the curve back.
  void StopLearn(bool keep);
  // "Learning 12 s", for the Curve field.
  std::string LearnLabel() const;
  void UpdateDynamicsPanel(const ParamValues& v);
  std::string Display(int param_id) const;
  // The folded Trigger section's summary: the threshold (or rise), then the
  bool SidechainMissing(const ParamValues& v, int group) const;

  iplug::igraphics::IGraphics& graphics_;
  EditorModel& model_;
  int selected_group_ = 0;
  int bound_band_ = -1;
  int shown_band_group_ = -1;
  int shown_band_group_b_ = -1;
  int touched_card_ = -1;  // The Dyn card last worked (0 = A, 1 = B).
  int bound_group_ = -1;
  bool sc_connected_ = false;

  EditorLayout layout_;
  bool drawer_open_ = false;
  // What the dynamics panel was last laid out for.
  std::string panel_key_;
  std::array<int, 2> card_state_ = {-1, -1};

  BandRibbon* ribbon_ = nullptr;
  PresetBar* preset_bar_ = nullptr;
  EqGraph* graph_ = nullptr;
  LevelMeter* input_meter_ = nullptr;
  LevelMeter* sidechain_meter_ = nullptr;
  LevelMeter* output_meter_ = nullptr;
  GainHandle* gain_handle_ = nullptr;
  iplug::igraphics::ITextControl* now_readout_ = nullptr;
  MiniLabel* mini_label_ = nullptr;

  // Band strip.
  StripPanel* strip_panel_ = nullptr;
  ParamField* type_field_ = nullptr;
  ParamField* chan_field_ = nullptr;
  ParamField* option_field_ = nullptr;
  MenuButton* curve_button_ = nullptr;
  iplug::igraphics::IRECT option_rect_;
  bool option_row_match_ = false;
  WDL_String curve_dir_;  // Where the last curve came from.
  Learn learn_ = Learn::kOff;
  int learn_band_ = -1;
  MatchCurve learn_before_;     // The curve before learning, for Cancel.
  double learn_shown_s_ = 0.0;  // Source seconds behind the curve shown.
  SpectrumAverage learn_reference_, learn_source_;
  ParamField* bypass_field_ = nullptr;
  ParamField* solo_field_ = nullptr;
  std::array<ParamField*, 3> dials_{};
  std::array<Card, 2> cards_;
  struct BandFieldControl {
    BandField field;
    ParamField* control;
  };
  std::vector<BandFieldControl> band_fields_;

  // Footer.
  Panel* footer_panel_ = nullptr;
  // One row: Bypass, Delta, Output, Gain Match, and the settings button.
  std::vector<iplug::igraphics::IControl*> footer_items_;
  std::vector<float> footer_widths_;
  TextButton* settings_button_ = nullptr;
  // The settings sheet (Lookahead, Scale, Analyzer, Tilt, SC spectrum),
  // over the window while open.
  Overlay* settings_overlay_ = nullptr;
  std::vector<iplug::igraphics::IControl*> settings_items_;
  bool settings_open_ = false;
  // Help mode: a click shows what a control does instead of working it.
  TextButton* help_button_ = nullptr;
  HelpOverlay* help_overlay_ = nullptr;
  bool help_mode_ = false;
  // Help for controls without a tooltip (one would pop up too often, as on
  // the graph).
  std::map<const iplug::igraphics::IControl*, std::string> help_texts_;
  TextButton* sc_button_ = nullptr;
  TextButton* match_button_ = nullptr;
  // The last Gain Match result shown on its button, and until when.
  int match_count_ = -1;
  std::chrono::steady_clock::time_point match_shown_until_;

  // Dynamics panel.
  DrawerTab* drawer_tab_ = nullptr;
  Panel* panel_bg_ = nullptr;
  RoutingMap* routing_ = nullptr;  // The thumbnail.
  GroupTabs* group_tabs_ = nullptr;
  iplug::igraphics::ITextControl* warning_ = nullptr;
  DetectorScope* scope_ = nullptr;
  TextButton* routing_button_ = nullptr;  // In place of a short thumbnail.
  // The selected group's pages, in signal order.
  static constexpr int kPageSource = 0, kPageTrigger = 1, kPageDetector = 2;
  PageTabs* page_tabs_ = nullptr;
  int page_ = kPageDetector;
  std::array<std::vector<int>, 3> page_fields_;  // Indices into group_fields_.
  struct GroupFieldControl {
    GroupField field;
    ParamField* control;
  };
  std::vector<GroupFieldControl> group_fields_;

  // The full routing map, over the window while open.
  Overlay* routing_overlay_ = nullptr;
  RoutingMap* routing_full_ = nullptr;
  TextButton* routing_close_ = nullptr;
  bool routing_open_ = false;

  DetectorHistory history_;
  SpectrumAnalyzer pre_analyzer_;
  SpectrumAnalyzer post_analyzer_;
  SpectrumAnalyzer sc_analyzer_;
  bool show_sc_ = true;    // The sidechain's spectrum, when one is connected.
  int analyzer_mode_ = 3;  // EqGraph::AnalyzerMode::kPreAndPost.
  double tilt_db_per_octave_ = 0.0;
  std::vector<float> samples_ = std::vector<float>(4096);
  std::vector<float> spectrum_pre_, spectrum_post_, spectrum_sc_;
  std::chrono::steady_clock::time_point last_idle_ =
      std::chrono::steady_clock::now();
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_UI_EDITOR_H_
