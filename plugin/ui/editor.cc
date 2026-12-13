#include "plugin/ui/editor.h"

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <utility>

#include "IControls.h"
#include "dsp/bands/match.h"
#include "model/assignment_check.h"
#include "model/band_clipboard.h"
#include "model/match_curve.h"
#include "model/slot_mapping.h"
#include "plugin/ui/band_ribbon.h"
#include "plugin/ui/choice_field.h"
#include "plugin/ui/eq_graph.h"
#include "plugin/ui/gain_handle.h"
#include "plugin/ui/level_meter.h"
#include "plugin/ui/param_field.h"
#include "plugin/ui/preset_bar.h"
#include "plugin/ui/routing_map.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/widgets.h"

namespace eeq {
namespace {

namespace ig = iplug::igraphics;

constexpr float kRow = kRowHeight;  // Touch-sized rows (model/editor_layout.h).
constexpr float kPitch = kRowPitch;
constexpr float kGap = 4.f;
constexpr int kField = static_cast<int>(ParamField::Style::kField);
constexpr int kToggle = static_cast<int>(ParamField::Style::kToggle);
constexpr int kDial = static_cast<int>(ParamField::Style::kDial);

// The docked panel's color over the background (kPanel at 60%), which the
// routing map uses to break lines where they cross.
const ig::IColor kDockedPanel(255, 34, 37, 42);

int Int(double v) { return static_cast<int>(std::lround(v)); }

// The band clipboard, shared by every instance in the process so a band can
// be copied from one All Stops EQ to another.
std::optional<BandClip>& Clipboard() {
  static std::optional<BandClip> clip;
  return clip;
}

// A learned reference spectrum (the Curve menu's Learn Reference), shared
// like the clipboard so it can be learned on one track and matched on
// another.
struct LearnedReference {
  MatchShape shape{};
  double seconds = 0.0;
};
std::optional<LearnedReference>& HeldReference() {
  static std::optional<LearnedReference> ref;
  return ref;
}

std::string Upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(c));
  return s;
}

ig::IRECT ToIRECT(const Rect& r) { return ig::IRECT(r.l, r.t, r.r, r.b); }

// Shows `c` at `r`, or hides it.
void Place(ig::IControl* c, bool show, const ig::IRECT& r = ig::IRECT()) {
  if (!c) return;
  if (show) {
    const ig::IRECT& cur = c->GetRECT();
    if (cur.L != r.L || cur.T != r.T || cur.R != r.R || cur.B != r.B) {
      c->SetTargetAndDrawRECTs(r);
    }
  }
  if (c->IsHidden() == show) c->Hide(!show);
}

ig::IRECT Row(const Rect& r, int row, float top_offset = 0.f) {
  const float t = r.t + top_offset + row * kPitch;
  return ig::IRECT(r.l, t, r.r, t + kRow);
}

}  // namespace

Editor::Editor(ig::IGraphics& graphics, EditorModel& model)
    : graphics_(graphics), model_(model) {
  graphics_.AttachPanelBackground(theme::kBackground);
  graphics_.EnableTooltips(true);
  // Attach order is drawing order: the dynamics drawer must cover the graph
  // and strip.
  BuildTop();
  BuildGraphArea();
  BuildStrip();
  BuildFooter();
  BuildPanel();
  BuildRoutingOverlay();  // Last: the overlays cover everything.
  BuildSettings();
  BuildHelp();  // Over everything, while on.
#if defined(APP_API)
  drawer_open_ = std::getenv("EEQ_DRAWER_OPEN") != nullptr;  // Screenshots.
  routing_open_ = std::getenv("EEQ_ROUTING_OPEN") != nullptr;
  settings_open_ = std::getenv("EEQ_SETTINGS_OPEN") != nullptr;
  help_mode_ = std::getenv("EEQ_HELP") != nullptr;
  if (const char* page = std::getenv("EEQ_PANEL_PAGE")) page_ = std::atoi(page);
#endif
  Layout();
  OnBandSelected(model_.SelectedBand());
#if defined(APP_API)
  // Screenshots: a tap in help mode at "x,y".
  if (const char* at = std::getenv("EEQ_HELP_AT"); at && help_mode_) {
    float x = 0.f, y = 0.f;
    if (std::sscanf(at, "%f,%f", &x, &y) == 2) {
      help_overlay_->OnMouseDown(x, y, ig::IMouseMod());
    }
  }
#endif
}

void Editor::BuildTop() {
  BandRibbon::Actions actions;
  actions.copy = [this](int band) {
    const MatchCurves match = model_.Match();
    Clipboard() = CopyBand(model_.Values(), band, &match);
  };
  actions.can_paste = [] { return Clipboard().has_value(); };
  actions.paste = [this](int section, const std::vector<int>& bands) {
    PasteBands(section, bands);
  };
  ribbon_ = new BandRibbon(ig::IRECT(), model_, std::move(actions));
  graphics_.AttachControl(ribbon_);
  preset_bar_ = new PresetBar(ig::IRECT(), model_);
  graphics_.AttachControl(preset_bar_);
}

void Editor::BuildGraphArea() {
  graph_ = new EqGraph(ig::IRECT(), model_);
  graphics_.AttachControl(graph_);
  input_meter_ = new LevelMeter(ig::IRECT(), "In", 2);
  graphics_.AttachControl(input_meter_);
  output_meter_ = new LevelMeter(ig::IRECT(), "Out", 2);
  graphics_.AttachControl(output_meter_);
  // Over the graph's right edge, so it's attached after the graph.
  gain_handle_ = new GainHandle(
      ig::IRECT(), GlobalParamId(GlobalField::kOutputGain), EqGraph::kRangeDb);
  gain_handle_->SetTooltip(
      "Output Gain. Drag up or down (Shift = fine); double-click or "
      "Option-click for 0 dB.");
  graphics_.AttachControl(gain_handle_);
  // The selected band's live dynamic offset, over the graph's corner.
  now_readout_ = new ig::ITextControl(
      ig::IRECT(), "",
      theme::Text(theme::kValue, theme::kTextDim, ig::EAlign::Near));
  now_readout_->SetIgnoreMouse(true);
  graphics_.AttachControl(now_readout_);
  mini_label_ = new MiniLabel(ig::IRECT());
  graphics_.AttachControl(mini_label_);
}

ParamField* Editor::AddBandField(BandField f, const char* label,
                                 float label_width, int style) {
  auto* c = new ParamField(ig::IRECT(), BandParamId(0, f), label, label_width,
                           static_cast<ParamField::Style>(style));
  graphics_.AttachControl(c);
  band_fields_.push_back({f, c});
  return c;
}

void Editor::BuildStrip() {
  strip_panel_ = new StripPanel(ig::IRECT(), model_);
  graphics_.AttachControl(strip_panel_);
  type_field_ = AddBandField(BandField::kType, "", 0.f, kField);
  type_field_->SetTooltip("Band type.");
  chan_field_ = AddBandField(BandField::kChan, "CHAN", 62.f, kField);
  chan_field_->SetTooltip("Which channels the band processes.");
  option_field_ = AddBandField(BandField::kOption, "OPTION", 62.f, kField);
  enum CurveAction {
    kLoad, kLearnSidechain, kLearnReference, kLearnSource, kInvert, kClear,
    kStopLearn, kCancelLearn
  };
  curve_button_ = new MenuButton(
      ig::IRECT(), "CURVE", 62.f,
      [this]() -> std::vector<MenuButton::Item> {
        if (learn_ != Learn::kOff) {
          return {{learn_ == Learn::kReference ? "Stop Learning (Keep "
                                                 "Reference)"
                                               : "Stop Learning (Keep Curve)",
                   kStopLearn},
                  {"Cancel Learning", kCancelLearn}};
        }
        const int band = std::max(0, model_.SelectedBand());
        const MatchCurve curve = model_.Match()[band];
        const std::optional<LearnedReference>& ref = HeldReference();
        char source[80];
        std::snprintf(source, sizeof(source),
                      "Learn Source (Match to the %.0f s Reference)",
                      ref ? ref->seconds : 0.0);
        return {
            {"Load Curve...", kLoad},
            {"", 0},
            {"Learn from Sidechain (Match the Input to It)", kLearnSidechain,
             sc_connected_},
            {"Learn Reference (Play the Sound to Match)", kLearnReference},
            {ref ? source : "Learn Source (Learn a Reference First)",
             kLearnSource, ref.has_value()},
            {"", 0},
            {"Invert (Correction)", kInvert, curve.loaded(), curve.inverted},
            {"Clear", kClear, curve.loaded()},
        };
      },
      [this](int action) {
        const int band = std::max(0, model_.SelectedBand());
        switch (action) {
          case kLoad:
            LoadCurve(band);
            break;
          case kLearnSidechain:
            StartLearn(Learn::kSidechain, band);
            break;
          case kLearnReference:
            StartLearn(Learn::kReference, band);
            break;
          case kLearnSource:
            StartLearn(Learn::kSource, band);
            break;
          case kInvert: {
            MatchCurve curve = model_.Match()[band];
            InvertMatchCurve(curve);
            model_.SetMatch(band, curve);
            break;
          }
          case kClear:
            model_.SetMatch(band, MatchCurve{});
            break;
          case kStopLearn:
            StopLearn(true);
            break;
          case kCancelLearn:
            StopLearn(false);
            break;
        }
      });
  curve_button_->SetTooltip(
      "The response this Match band imposes: loaded from an impulse "
      "response (.wav) or a measurement (frequency / dB text, e.g. from "
      "REW), or learned from audio as it plays, and smoothed to 1/6 octave. "
      "Learn from Sidechain matches this track's input to the sidechain; "
      "without one, Learn Reference on the sound to match, then Learn "
      "Source here. Invert turns a measurement into its correction.");
  graphics_.AttachControl(curve_button_);
  bypass_field_ = AddBandField(BandField::kBypass, "BYP", 0.f, kToggle);
  solo_field_ = AddBandField(BandField::kSolo, "SOLO", 0.f, kToggle);
  dials_[0] = AddBandField(BandField::kX, "FREQ", 0.f, kDial);
  dials_[1] = AddBandField(BandField::kY, "GAIN", 0.f, kDial);
  dials_[2] = AddBandField(BandField::kZ, "Q", 0.f, kDial);
  for (ParamField* d : dials_) {
    d->SetTooltip("Drag (Shift = fine) or scroll; double-click to type.");
  }

  for (int slot = 0; slot < 2; ++slot) {
    const bool a = slot == 0;
    Card& c = cards_[slot];
    c.panel = new CardPanel(ig::IRECT(), a ? "DYN A" : "DYN B");
    c.panel->SetTitleInsetRight(18.f);
    graphics_.AttachControl(c.panel);
    c.alert = new AlertIcon(ig::IRECT());
    graphics_.AttachControl(c.alert);
    c.group = AddBandField(a ? BandField::kDynGroup : BandField::kDynBGroup, "",
                           0.f, kField);
    c.group->SetTooltip("The dynamics group this assignment follows.");
    c.target_menu = AddBandField(
        a ? BandField::kDynTarget : BandField::kDynBTarget, "", 0.f, kField);
    c.target_menu->SetTooltip(
        "What the group moves: Gain (dB), Freq (octaves), Morph (Vowel "
        "morph; width for Band Shelf and Tilt) or Shape (a Vocoder's shape, "
        "from a Spectrum group, or a Match band's amount; negative "
        "inverts). Gain follows the group's Ratio up to MAX; the others move "
        "by their AMOUNT across the group's Span.");
    c.range_dial = AddBandField(
        a ? BandField::kDynRange : BandField::kDynBRange, "RANGE", 0.f, kDial);
    c.range_field = AddBandField(
        a ? BandField::kDynRange : BandField::kDynBRange, "", 0.f, kField);
    if (a) {
      c.makeup = AddBandField(BandField::kDynMakeup, "MAKEUP", 46.f, kField);
      c.makeup_dial = AddBandField(BandField::kDynMakeup, "MAKEUP", 0.f, kDial);
      for (ParamField* m : {c.makeup, c.makeup_dial}) {
        m->SetTooltip(
            "Broadband gain that offsets the band's dynamic gain change (0% "
            "= none, 100% = full).");
      }
    }
    // Working a card shows its group in the dynamics panel.
    for (ParamField* f : {c.group, c.target_menu, c.range_dial, c.range_field,
                          c.makeup, c.makeup_dial}) {
      if (f) f->SetOnTouch([this, slot] { OnCardTouched(slot); });
    }
    c.disconnect = new TextButton(
        ig::IRECT(), "\xc3\x97",
        [this, a] {
          const int band = std::max(0, model_.SelectedBand());
          model_.SetValueGesture(
              BandParamId(band, a ? BandField::kDynOn : BandField::kDynBOn),
              0.0);
        },
        TextButton::Style::kGhost);
    c.disconnect->SetTooltip("Disconnect from the group.");
    graphics_.AttachControl(c.disconnect);
    c.connect = new TextButton(
        ig::IRECT(), "+ Connect", [this, slot] { Connect(slot); },
        TextButton::Style::kOutline);
    graphics_.AttachControl(c.connect);
  }
}

void Editor::BuildFooter() {
  footer_panel_ = new Panel(ig::IRECT());
  graphics_.AttachControl(footer_panel_);
  auto add = [&](ig::IControl* c, float width) {
    graphics_.AttachControl(c);
    footer_items_.push_back(c);
    footer_widths_.push_back(width);
  };
  auto field = [&](GlobalField f, const char* label, float label_width,
                   ParamField::Style style, const char* tooltip) {
    auto* c = new ParamField(ig::IRECT(), GlobalParamId(f), label, label_width,
                             style);
    c->SetTooltip(tooltip);
    return c;
  };
  add(field(GlobalField::kBypass, "BYPASS", 0.f, ParamField::Style::kToggle,
            "Bypass the whole EQ (the dynamics keep listening, so it comes "
            "back without a jump)."),
      76.f);
  add(field(GlobalField::kDelta, "\xce\x94", 0.f, ParamField::Style::kToggle,
            "Delta: hear only what the EQ changes (the output minus the "
            "input)."),
      44.f);
  add(field(GlobalField::kOutputMode, "OUTPUT", 50.f,
            ParamField::Style::kField,
            "Output mode: Normal, or a split, which sends what bands 1-4 pick "
            "out and the rest to different channels (ABOUT.md 3.D)."),
      190.f);
  match_button_ = new TextButton(ig::IRECT(), "GAIN MATCH", [this] {
    if (model_.GainMatchProgress() >= 0.f) {
      model_.CancelGainMatch();
    } else {
      model_.StartGainMatch();
    }
  });
  match_button_->SetTooltip(
      "Gain Match, for fair comparisons: with audio playing, measures the "
      "output against the input (K-weighted loudness, 3 seconds) and moves "
      "Output Gain so the output is as loud as the input, so Bypass and A/B "
      "compare the sound rather than the level. Silence and Bypass, Delta, "
      "Solo and SC Listen don't count. Click again to cancel; undo puts "
      "Output Gain back.");
  add(match_button_, 120.f);
  settings_button_ = new TextButton(
      ig::IRECT(), "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2",
      [this] { SetSettingsOpen(!settings_open_); });
  settings_button_->SetTooltip(
      "Settings: Lookahead, Scale, the analyzer and its tilt, and the "
      "sidechain spectrum.");
  graphics_.AttachControl(settings_button_);
  help_button_ = new TextButton(ig::IRECT(), "?",
                                [this] { SetHelpMode(!help_mode_); });
  help_button_->SetTooltip(
      "Help: tap anything to see what it does (or rest the mouse on it).");
  graphics_.AttachControl(help_button_);
}

void Editor::BuildHelp() {
  help_overlay_ = new HelpOverlay(
      ig::IRECT(),
      [this](float x, float y) {
        // The topmost shown control under the point with something to say.
        HelpOverlay::Help help;
        for (int i = graphics_.NControls() - 1; i >= 0; --i) {
          const ig::IControl* c = graphics_.GetControl(i);
          if (!c || c == help_overlay_ || c->IsHidden() ||
              !c->GetRECT().Contains(x, y)) {
            continue;
          }
          const auto extra = help_texts_.find(c);
          const char* tip = c->GetTooltip();
          if (extra != help_texts_.end()) {
            help.text = extra->second;
          } else if (tip && *tip) {
            help.text = tip;
          } else {
            continue;
          }
          help.target = c->GetRECT();
          break;
        }
        return help;
      },
      [this] { SetHelpMode(false); });
  graphics_.AttachControl(help_overlay_);
  help_texts_[graph_] =
      "The EQ graph: each band's node and the curve they make. Drag a node "
      "to move its band (frequency across, gain up and down); a press within "
      "a finger's width grabs the nearest node. Double-click a node to turn "
      "its band on or off; scroll on it to change Q. The selected band's A "
      "and B rings (or tabs) set how far its dynamics move it: drag one "
      "away from the node. Option-drag and Command-drag on a node do the "
      "same; the band strip below has every setting as a field or dial.";
  help_texts_[ribbon_] =
      "The bands, left to right as on the graph. Click one to select it; "
      "click the selected one for its type and the band menu (copy, paste, "
      "bypass). The dot turns a band on or off. Press and hold, or "
      "right-click, for the band menu; Shift-click and Command-click "
      "select several.";
}

void Editor::SetHelpMode(bool on) {
  help_mode_ = on;
  help_overlay_->Clear();
  Place(help_overlay_, on, graphics_.GetBounds());
  help_button_->SetOn(on);
  graphics_.SetAllControlsDirty();
}

// The settings sheet, attached last with the routing map so it covers the
// editor.
void Editor::BuildSettings() {
  settings_overlay_ = new Overlay(ig::IRECT(), "SETTINGS",
                                  [this] { SetSettingsOpen(false); });
  graphics_.AttachControl(settings_overlay_);
  auto add = [&](ig::IControl* c) {
    graphics_.AttachControl(c);
    settings_items_.push_back(c);
    return c;
  };
  add(new ParamField(ig::IRECT(), GlobalParamId(GlobalField::kLookahead),
                     "LOOKAHEAD", 96.f, ParamField::Style::kField))
      ->SetTooltip(
          "Delays the audio so the detectors hear it early and the dynamics "
          "act on time (the host compensates for the delay).");
  auto* scale = static_cast<ParamField*>(
      add(new ParamField(ig::IRECT(), GlobalParamId(GlobalField::kGlobalScale),
                         "SCALE", 96.f, ParamField::Style::kField)));
  scale->SetTooltip(
      "Scales every band's gain, static and dynamic: 0% is flat, 50% is half "
      "the curve in dB, negative inverts it. Freq and Morph aren't scaled, "
      "so pitch and vowel tracking stay in tune.");
  add(new ChoiceField(ig::IRECT(), "ANALYZER", 96.f,
                      {"Off", "Pre", "Post", "Pre+Post"}, analyzer_mode_,
                      [this](int i) {
                        analyzer_mode_ = i;
                        pre_analyzer_.Clear();
                        post_analyzer_.Clear();
                      }));
  static const double kTilts[] = {0.0, 3.0, 4.5, 6.0};
  add(new ChoiceField(ig::IRECT(), "TILT", 96.f,
                      {"0 dB", "3 dB", "4.5 dB", "6 dB"}, 0,
                      [this](int i) { tilt_db_per_octave_ = kTilts[i]; }));
  sc_button_ = new TextButton(ig::IRECT(), "SIDECHAIN SPECTRUM", [this] {
    show_sc_ = !show_sc_;
    sc_analyzer_.Clear();
  });
  sc_button_->SetTooltip(
      "Show the sidechain's spectrum (amber) behind the curves, when a "
      "sidechain is connected.");
  add(sc_button_);
}

void Editor::SetSettingsOpen(bool open) {
  settings_open_ = open;
  LayoutSettings();
  graphics_.SetAllControlsDirty();
}

// A sheet above the footer's right end (or centered when there's no
// footer), a row per setting.
void Editor::LayoutSettings() {
  const ig::IRECT b = graphics_.GetBounds();
  const bool show = settings_open_;
  Place(settings_overlay_, show, b);
  const float w = std::min(320.f, b.W() - 16.f);
  const float h = 44.f + settings_items_.size() * kPitch + 12.f;
  ig::IRECT panel;
  if (layout_.show_footer) {
    const float r = layout_.footer.r, bottom = layout_.footer.t - 6.f;
    panel = ig::IRECT(r - w, bottom - h, r, bottom);
  } else {
    panel = ig::IRECT(b.MW() - w / 2.f, b.MH() - h / 2.f, b.MW() + w / 2.f,
                      b.MH() + h / 2.f);
  }
  settings_overlay_->SetPanel(panel);
  const ig::IRECT rows = panel.GetReducedFromTop(44.f).GetHPadded(-12.f);
  for (size_t i = 0; i < settings_items_.size(); ++i) {
    const float t = rows.T + i * kPitch;
    Place(settings_items_[i], show, ig::IRECT(rows.L, t, rows.R, t + kRow));
  }
}

void Editor::BuildPanel() {
  drawer_tab_ = new DrawerTab(
      ig::IRECT(), model_, [this](int g) { return graph_->group_active(g); },
      [this] {
        drawer_open_ = !drawer_open_;
        Layout();
      });
  graphics_.AttachControl(drawer_tab_);

  panel_bg_ = new Panel(ig::IRECT());
  graphics_.AttachControl(panel_bg_);
  RoutingMap::Callbacks cb;
  cb.select_group = [this](int g) { SelectGroup(g); };
  cb.selected_group = [this] { return selected_group_; };
  cb.group_active = [this](int g) { return graph_->group_active(g); };
  cb.group_gain_db = [this](int g) { return graph_->group_gain_db(g); };
  cb.open = [this] { SetRoutingOpen(true); };
  routing_ = new RoutingMap(ig::IRECT(), model_, std::move(cb), true);
  graphics_.AttachControl(routing_);
  group_tabs_ = new GroupTabs(
      ig::IRECT(), model_, selected_group_,
      [this](int g) { SelectGroup(g); },
      [this](int g) { return graph_->group_active(g); },
      [this](int g) { return graph_->group_gain_db(g); });
  graphics_.AttachControl(group_tabs_);
  warning_ = new ig::ITextControl(ig::IRECT(), "",
                                  theme::Text(theme::kSmall, theme::kCaution));
  warning_->SetIgnoreMouse(true);
  graphics_.AttachControl(warning_);
  scope_ = new DetectorScope(ig::IRECT(), model_, history_, *graph_,
                             selected_group_);
  graphics_.AttachControl(scope_);
  sidechain_meter_ = new LevelMeter(ig::IRECT(), "SC", 2);
  sidechain_meter_->SetTooltip(
      "Sidechain input level. Click to reset the peak readout.");
  graphics_.AttachControl(sidechain_meter_);

  routing_button_ = new TextButton(ig::IRECT(), "ROUTING \xe2\x86\x97",
                                   [this] { SetRoutingOpen(true); });
  routing_button_->SetTooltip("Open the routing map.");
  graphics_.AttachControl(routing_button_);
  page_tabs_ = new PageTabs(
      ig::IRECT(), {"SOURCE", "TRIGGER", "DETECTOR"}, page_,
      [this](int page) { SelectPage(page); },
      [this](int page) {
        // The tracking modes don't use the trigger.
        return page != kPageTrigger ||
               UsesGainComputer(static_cast<DetectMode>(Int(model_.Values()[
                   GroupParamId(selected_group_, GroupField::kDetect)])));
      });
  page_tabs_->SetTooltip(
      "The group's settings, in signal order: Source (what the detector "
      "listens to), Trigger (threshold, ratio and the rest of the gain "
      "computer; not used by the Vowel and Pitch modes) and Detector (the "
      "scope and ballistics).");
  graphics_.AttachControl(page_tabs_);
  auto add = [&](int page, GroupField f, const char* label,
                 const char* tooltip, int style = kField) {
    auto* c = new ParamField(ig::IRECT(), GroupParamId(0, f), label, 52.f,
                             static_cast<ParamField::Style>(style));
    c->SetTooltip(tooltip);
    graphics_.AttachControl(c);
    page_fields_[page].push_back(static_cast<int>(group_fields_.size()));
    group_fields_.push_back({f, c});
  };
  add(kPageDetector, GroupField::kAttack, "Attack",
      "How fast the group responds as the level rises (Vowel/Pitch: toward "
      "a higher tracked value). A compressor's attack, a gate's opening.");
  add(kPageDetector, GroupField::kHold, "Hold",
      "How long the group holds before releasing once the level drops.");
  add(kPageDetector, GroupField::kRelease, "Release",
      "How fast the group responds as the level falls (Vowel/Pitch: toward a "
      "lower tracked value). A compressor's release, a gate's closing.");
  add(kPageDetector, GroupField::kLink, "Link",
      "Stereo link: 100% detects L and R together, 0% separately.");
  add(kPageTrigger, GroupField::kThreshold, "Threshold",
      "Level (dBFS) the detector must cross. In Transient detection, Rise "
      "takes its place.");
  add(kPageTrigger, GroupField::kRise, "Rise",
      "Transient detection: how far (dB) the fast level must jump above the "
      "recent average (RMS Win), the same for soft and hard hits.");
  add(kPageTrigger, GroupField::kRatio, "Ratio",
      "Ratio (Gain targets): dB in per dB of change, like a compressor "
      "(Mode Above, a cut) or an expander/gate (Mode Below, a cut); the "
      "band's MAX is the most it changes. Infinity: a limiter or gate. "
      "Span (Freq, Morph and Shape targets): how far (dB) past the "
      "threshold they reach their full AMOUNT. One control sets both: Span "
      "= 60 dB / (Ratio - 1), so 4:1 is 20 dB. It shows the one the "
      "group's bands use (both, the Span rounded, if they use both).");
  add(kPageTrigger, GroupField::kKnee, "Knee",
      "Soft knee: the width (dB) of the bend around the threshold; 0 = "
      "hard knee.");
  add(kPageTrigger, GroupField::kHysteresis, "Hyst",
      "Hysteresis: once the trigger fires, how far (dB) it must fall back "
      "past the threshold to release. Keeps a gate from chattering on "
      "audio near the threshold.");
  add(kPageTrigger, GroupField::kMode, "Mode",
      "Above: fire when the trigger is above the threshold. Below: fire when "
      "it is below (e.g. lift lows when the mix gets quiet).");
  add(kPageTrigger, GroupField::kRmsWindow, "RMS Win",
      "Time constant of the slow average used by transient detection.");
  add(kPageSource, GroupField::kDetect, "Detect",
      "Level: D follows the detector's level against the Threshold "
      "(compressor-like). Transient: D follows how far the level jumps above "
      "its recent average, against the Rise, the same for soft and hard hits "
      "(attacks; a transient shaper). Vowel: D follows the "
      "sung vowel of the detector input (D = Morph / 4; a Vowel band at OO "
      "with Dyn Target Morph and Dyn Range +4 follows it). Pitch: D follows "
      "the pitch (a band at 27.5 Hz with Dyn Target Freq and Dyn Range "
      "+8 oct follows f0; 55 Hz follows the 2nd harmonic). Tracking holds "
      "its last value through silence and unvoiced sounds. In both, Dyn "
      "Target Gain applies while the input is voiced (vowels, sung or "
      "pitched notes), not through consonants or silence. Use a clean, "
      "single-voice sidechain. Spectrum: analyzes the input's spectral "
      "envelope (16 bands, 100 Hz - 8 kHz). A Vocoder band takes on its "
      "shape (Dyn Target Shape); any other band runs the trigger on the "
      "level at its own frequency, so each band ducks or opens by what's "
      "in its own region (Dyn Target Freq: follows the loudest point "
      "within Dyn Range).");
  add(kPageSource, GroupField::kScFilter, "SC Filter",
      "Optional filter on the detector input.");
  add(kPageSource, GroupField::kScHz, "SC Hz", "Sidechain filter frequency.");
  add(kPageSource, GroupField::kScListen, "SC LISTEN",
      "Listen to the filtered detector input.", kToggle);
}

void Editor::BuildRoutingOverlay() {
  routing_overlay_ =
      new Overlay(ig::IRECT(), "ROUTING", [this] { SetRoutingOpen(false); });
  graphics_.AttachControl(routing_overlay_);
  RoutingMap::Callbacks cb;
  cb.select_group = [this](int g) { SelectGroup(g); };
  cb.selected_group = [this] { return selected_group_; };
  cb.group_active = [this](int g) { return graph_->group_active(g); };
  cb.group_gain_db = [this](int g) { return graph_->group_gain_db(g); };
  routing_full_ = new RoutingMap(ig::IRECT(), model_, std::move(cb), false);
  routing_full_->SetBackground(theme::kPanel);
  graphics_.AttachControl(routing_full_);
  routing_close_ = new TextButton(ig::IRECT(), "DONE",
                                  [this] { SetRoutingOpen(false); });
  graphics_.AttachControl(routing_close_);
}

void Editor::SetRoutingOpen(bool open) {
  routing_open_ = open;
  LayoutRoutingOverlay();
  graphics_.SetAllControlsDirty();
}

// The full map fills the window less a margin, with the title and Done
// above it; its labels and heads scale up with the window, up to 1.6x.
void Editor::LayoutRoutingOverlay() {
  const ig::IRECT b = graphics_.GetBounds();
  const bool show = routing_open_;
  Place(routing_overlay_, show, b);
  const ig::IRECT panel = b.GetPadded(-std::clamp(b.W() * 0.03f, 8.f, 28.f));
  routing_overlay_->SetPanel(panel);
  const ig::IRECT title = panel.GetFromTop(44.f);
  Place(routing_close_, show,
        title.GetFromRight(88.f).GetPadded(-6.f).GetTranslated(-4.f, 0.f));
  const ig::IRECT area = panel.GetReducedFromTop(44.f).GetPadded(-12.f);
  routing_full_->SetScale(std::clamp(
      std::min(area.W() / 380.f, area.H() / 180.f), 1.f, 1.6f));
  Place(routing_full_, show, area);
}

void Editor::Layout() {
  const ig::IRECT b = graphics_.GetBounds();
  layout_ = ComputeEditorLayout(b.W(), b.H(), drawer_open_);
  const EditorLayout& L = layout_;
  // The background was attached at the first size; keep it covering the
  // window, or a larger window shows uncleared areas between the panels.
  Place(graphics_.GetBackgroundControl(), true, b);

  Place(ribbon_, L.show_top, ToIRECT(L.ribbon));
  ribbon_->SetShowPower(L.ribbon_power);
  Place(preset_bar_, L.show_top, ToIRECT(L.preset).GetVPadded(-2.f));
  preset_bar_->SetShowUndo(L.preset_undo);

  Place(graph_, true, ToIRECT(L.graph));
  Place(input_meter_, L.show_meters, ToIRECT(L.in_meter));
  Place(output_meter_, L.show_meters, ToIRECT(L.out_meter));
  Place(gain_handle_, true,
        ToIRECT(L.graph).GetFromRight(
            std::min(GainHandle::kWidth, L.graph.w())));
  const bool graph_only_tiers =
      L.tier == LayoutTier::kSmall || L.tier == LayoutTier::kMinimum;
  Place(now_readout_, !graph_only_tiers,
        ig::IRECT(L.graph.l + 6.f, L.graph.t + 4.f,
                  std::min(L.graph.r, L.graph.l + 260.f), L.graph.t + 18.f));
  Place(mini_label_, graph_only_tiers,
        ig::IRECT(L.graph.l + 6.f, L.graph.t + 5.f,
                  std::min(L.graph.r - 6.f, L.graph.l + 340.f),
                  L.graph.t + 23.f));

  LayoutStrip();
  LayoutFooter();

  Place(drawer_tab_, L.show_drawer_tab, ToIRECT(L.drawer_tab));
  panel_bg_->SetSolid(L.panel_overlay);
  Place(panel_bg_, L.show_panel, ToIRECT(L.panel));
  routing_->SetBackground(L.panel_overlay ? theme::kPanel : kDockedPanel);

  const ParamValues v = model_.Values();
  LayoutCards(v, true);
  LayoutPanel(v, true);
  LayoutRoutingOverlay();
  Place(help_overlay_, help_mode_, b);
  help_overlay_->SetExitRect(help_button_->GetRECT());
  help_button_->SetOn(help_mode_);
  graphics_.SetAllControlsDirty();
}

void Editor::LayoutStrip() {
  const EditorLayout& L = layout_;
  const StripLayout& s = L.strip;
  const bool show = L.show_strip;
  Place(strip_panel_, show, ToIRECT(s.shape));
  const Rect& info = s.info;
  // The band's number badge (drawn by the strip panel), then its type.
  Place(type_field_, show,
        Row(info, 0).GetReducedFromLeft(StripPanel::kBadgeWidth));
  Place(chan_field_, show && !s.compact, Row(info, 1));
  option_rect_ = Row(info, s.compact ? 1 : 2);
  Place(option_field_, show && !option_row_match_, option_rect_);
  Place(curve_button_, show && option_row_match_, option_rect_);
  const ig::IRECT toggles = Row(info, s.compact ? 2 : 3);
  Place(bypass_field_, show, toggles.GetGridCell(0, 1, 2).GetHPadded(-1.f));
  Place(solo_field_, show, toggles.GetGridCell(1, 1, 2).GetHPadded(-1.f));
  for (int i = 0; i < 3; ++i) Place(dials_[i], show, ToIRECT(s.dials[i]));
}

void Editor::PlaceOptionRow(BandType type) {
  option_row_match_ = type == BandType::kMatch;
  const bool show = layout_.show_strip;
  Place(option_field_, show && !option_row_match_, option_rect_);
  Place(curve_button_, show && option_row_match_, option_rect_);
}

void Editor::LoadCurve(int band) {
  WDL_String file;
  WDL_String dir = curve_dir_;
  graphics_.PromptForFile(
      file, dir, ig::EFileAction::Open, "wav wave txt frd csv",
      [this, band](const WDL_String& chosen, const WDL_String& path) {
        if (!chosen.GetLength()) return;  // Cancelled.
        curve_dir_ = path;
        std::string error;
        const std::optional<MatchCurve> curve =
            LoadMatchFile(chosen.Get(), &error);
        if (!curve) {
          graphics_.ShowMessageBox(("Can't load the curve: " + error).c_str(),
                                   "All Stops EQ", ig::kMB_OK);
          return;
        }
        model_.SetMatch(band, *curve);
      });
}

void Editor::StartLearn(Learn mode, int band) {
  learn_ = mode;
  learn_band_ = band;
  learn_before_ = model_.Match()[band];
  learn_shown_s_ = 0.0;
  learn_reference_.Clear();
  learn_source_.Clear();
}

void Editor::UpdateLearn(bool final) {
  if (learn_ == Learn::kOff || learn_ == Learn::kReference) return;
  const double fs = model_.SampleRate();
  const double seconds = learn_source_.Seconds(fs);
  if (!final && seconds - learn_shown_s_ < 1.0) return;
  std::optional<MatchShape> reference;
  if (learn_ == Learn::kSidechain) {
    reference = learn_reference_.Shape(fs);
  } else if (HeldReference()) {
    reference = HeldReference()->shape;
  }
  const std::optional<MatchShape> source = learn_source_.Shape(fs);
  if (!reference || !source) return;
  learn_shown_s_ = seconds;
  MatchCurve curve;
  SetMatchCurve(curve,
                learn_ == Learn::kSidechain ? "Learned from sidechain"
                                            : "Learned from reference",
                MatchDifference(*reference, *source));
  model_.SetMatch(learn_band_, curve);
}

void Editor::StopLearn(bool keep) {
  const Learn mode = learn_;
  if (mode == Learn::kOff) return;
  const char* nothing = nullptr;
  if (!keep) {
    if (mode != Learn::kReference) model_.SetMatch(learn_band_, learn_before_);
  } else if (mode == Learn::kReference) {
    const double fs = model_.SampleRate();
    if (const std::optional<MatchShape> shape = learn_reference_.Shape(fs)) {
      HeldReference() = LearnedReference{*shape, learn_reference_.Seconds(fs)};
    } else {
      nothing = "No audio was heard, so no reference was learned.";
    }
  } else {
    UpdateLearn(true);
    if (learn_shown_s_ == 0.0) {
      nothing = mode == Learn::kSidechain
                    ? "Nothing was learned: it needs audio on both the input "
                      "and the sidechain."
                    : "No audio was heard on the input, so nothing was "
                      "learned.";
    }
  }
  learn_ = Learn::kOff;
  if (nothing) graphics_.ShowMessageBox(nothing, "All Stops EQ", ig::kMB_OK);
}

std::string Editor::LearnLabel() const {
  const double fs = model_.SampleRate();
  const double seconds = learn_ == Learn::kReference
                             ? learn_reference_.Seconds(fs)
                             : learn_source_.Seconds(fs);
  char text[48];
  std::snprintf(text, sizeof(text), "%s %.0f s",
                learn_ == Learn::kReference ? "Learning ref" : "Learning",
                seconds);
  return text;
}

void Editor::Connect(int slot) {
  const int band = std::max(0, model_.SelectedBand());
  const auto edits = ConnectEdits(model_.Values(), band, slot, selected_group_);
  for (const auto& [id, value] : edits) model_.BeginEdit(id);
  for (const auto& [id, value] : edits) model_.SetEdit(id, value);
  for (const auto& [id, value] : edits) model_.EndEdit(id);
}

void Editor::LayoutCards(const ParamValues& v, bool force) {
  const int band = std::max(0, model_.SelectedBand());
  std::array<bool, 2> used{}, gain{}, max_label{};
  for (int slot = 0; slot < 2; ++slot) {
    const bool a = slot == 0;
    const auto target = static_cast<DynTarget>(Int(v[BandParamId(
        band, a ? BandField::kDynTarget : BandField::kDynBTarget)]));
    max_label[slot] = target == DynTarget::kGain;  // MAX, else AMOUNT.
    used[slot] =
        v[BandParamId(band, a ? BandField::kDynOn : BandField::kDynBOn)] >= 0.5;
    gain[slot] = used[slot] && target == DynTarget::kGain;
  }
  // Each card's check (D25), and its target menu with the targets the band
  // type ignores greyed.
  const auto type =
      static_cast<BandType>(Int(v[BandParamId(band, BandField::kType)]));
  std::array<AlertIcon::Level, 2> alert{};
  for (int slot = 0; slot < 2; ++slot) {
    const AssignmentCheck check = CheckAssignment(v, band, slot);
    alert[slot] = check.alert() ? AlertIcon::Level::kAlert
                  : check.status == AssignmentStatus::kNote
                      ? AlertIcon::Level::kNote
                      : AlertIcon::Level::kNone;
    cards_[slot].alert->Set(alert[slot], check.message);
    const int group = Int(v[BandParamId(
        band, slot == 0 ? BandField::kDynGroup : BandField::kDynBGroup)]);
    const auto detect = static_cast<DetectMode>(Int(v[GroupParamId(
        std::clamp(group, 0, kNumGroups - 1), GroupField::kDetect)]));
    const std::string& type_name =
        ParamTable()[BandParamId(0, BandField::kType)]
            .enum_labels[static_cast<size_t>(type)];
    std::vector<std::string> labels;
    std::vector<bool> enabled;
    const std::vector<std::string>& names =
        ParamTable()[BandParamId(0, BandField::kDynTarget)].enum_labels;
    for (size_t t = 0; t < names.size(); ++t) {
      const auto target = static_cast<DynTarget>(t);
      const bool affects = TargetAffects(type, target);
      std::string label = names[t];
      if (!affects) {
        label += "  (no effect on " + type_name + ")";
      } else if (type == BandType::kVocoder && target == DynTarget::kShape &&
                 detect != DetectMode::kSpectrum) {
        label += "  (needs a Spectrum group)";
      } else if (TrackingRange(type, detect, target)) {
        label += detect == DetectMode::kPitch ? "  (tracks the note)"
                 : target == DynTarget::kFreq ? "  (follows the formant)"
                                              : "  (follows the vowel)";
      } else if (target == DynTarget::kGain &&
                 (detect == DetectMode::kVowel ||
                  detect == DetectMode::kPitch)) {
        label += "  (while voiced)";
      }
      labels.push_back(std::move(label));
      enabled.push_back(affects);
    }
    cards_[slot].target_menu->SetMenuLabels(std::move(labels));
    cards_[slot].target_menu->SetMenuEnabled(std::move(enabled));
  }
  // Dyn Makeup is one parameter; it sits in the first card with a gain.
  const int makeup_slot = gain[0] ? 0 : gain[1] ? 1 : -1;
  const bool show = layout_.show_strip;
  const bool compact = layout_.strip.compact;
  std::array<int, 2> state{};
  for (int slot = 0; slot < 2; ++slot) {
    state[slot] = used[slot] | (compact << 1) | (show << 2) |
                  ((makeup_slot == slot) << 3) | (max_label[slot] << 4) |
                  (static_cast<int>(alert[slot]) << 5);
  }
  if (!force && state == card_state_) return;
  card_state_ = state;
  graphics_.SetAllControlsDirty();  // As in LayoutPanel().

  ParamField* makeup = cards_[0].makeup;
  ParamField* makeup_dial = cards_[0].makeup_dial;
  Place(makeup, false);
  Place(makeup_dial, false);
  for (int slot = 0; slot < 2; ++slot) {
    Card& c = cards_[slot];
    const Rect& r = layout_.strip.cards[slot];
    const bool u = show && used[slot];
    const bool has_makeup = u && makeup_slot == slot;
    // A Gain target's range is the most the group's ratio may change it;
    // the other targets move by their range across the group's Span.
    const bool max = max_label[slot];
    const char* range_label = max ? "MAX" : "AMOUNT";
    c.range_dial->SetLabel(range_label);
    for (ParamField* f : {c.range_dial, c.range_field}) {
      f->SetTooltip(
          max ? "Max: the most this band's gain changes (dB; negative cuts, "
                "positive boosts). Below it the change follows the group's "
                "Ratio, like a compressor's or gate's Range. The card shows "
                "the change now. Also: drag the A/B handle in the graph."
              : "Amount: how far the target moves once the level is the "
                "group's Span past its threshold (octaves for Freq, morph "
                "steps for Morph, % for Shape). Also: drag the A/B handle in "
                "the graph.");
    }
    Place(c.panel, show, ToIRECT(r));
    const Rect in = {r.l + 7.f, r.t + 7.f, r.r - 7.f, r.b - 7.f};
    Place(c.disconnect, u,
          ig::IRECT(in.r - 15.f, in.t - 2.f, in.r + 1.f, in.t + 14.f));
    // Beside the "DYN A" title.
    Place(c.alert, u && alert[slot] != AlertIcon::Level::kNone,
          ig::IRECT(in.l + 40.f, in.t - 1.f, in.l + 54.f, in.t + 13.f));
    const float y = in.t + 17.f;
    Place(c.connect, show && !used[slot],
          ig::IRECT(in.l, y, in.r, std::min(in.b, y + 40.f)));
    if (!compact) {
      // Group and target share a row; Range and Makeup below, as dials
      // when they fit.
      const float split = in.l + (in.r - in.l) * 0.55f;
      Place(c.group, u, ig::IRECT(in.l, y, split - 2.f, y + kRow));
      Place(c.target_menu, u, ig::IRECT(split + 2.f, y, in.r, y + kRow));
      const float rest_t = y + kPitch + 2.f;
      if (in.b + 4.f - rest_t >= 54.f) {
        const float mid = (in.l + in.r) / 2.f;
        Place(c.range_dial, u, ig::IRECT(in.l, rest_t, mid, in.b + 4.f));
        Place(c.range_field, false);
        if (has_makeup) {
          Place(makeup_dial, true, ig::IRECT(mid, rest_t, in.r, in.b + 4.f));
        }
      } else {
        c.range_field->SetLabelWidth(46.f);
        c.range_field->SetLabel(range_label);
        Place(c.range_dial, false);
        Place(c.range_field, u, ig::IRECT(in.l, rest_t, in.r, rest_t + kRow));
        if (has_makeup) {
          Place(makeup, true,
                ig::IRECT(in.l, rest_t + kPitch, in.r, rest_t + kPitch + kRow));
        }
      }
    } else {
      c.range_field->SetLabelWidth(0.f);
      c.range_field->SetLabel("");
      Place(c.group, u, ig::IRECT(in.l, y, in.r, y + kRow));
      const ig::IRECT row(in.l, y + kPitch, in.r, y + kPitch + kRow);
      Place(c.target_menu, u, row.GetGridCell(0, 1, 2).GetHPadded(-1.f));
      Place(c.range_field, u, row.GetGridCell(1, 1, 2).GetHPadded(-1.f));
      Place(c.range_dial, false);
    }
  }
}

void Editor::LayoutFooter() {
  const bool show = layout_.show_footer;
  const ig::IRECT r = ToIRECT(layout_.footer);
  Place(footer_panel_, show, r);
  ig::IRECT row = r.GetPadded(-4.f).GetHPadded(-3.f);
  Place(settings_button_, show, row.ReduceFromRight(44.f));
  row.ReduceFromRight(6.f);
  Place(help_button_, show, row.ReduceFromRight(44.f));
  for (size_t i = 0; i < footer_items_.size(); ++i) {
    if (i > 0) row.ReduceFromLeft(8.f);
    // The row's items shrink to fit a narrow footer, keeping their order.
    const float w = std::min(footer_widths_[i], std::max(0.f, row.W() - 8.f));
    Place(footer_items_[i], show && w >= 30.f, row.ReduceFromLeft(w));
  }
  LayoutSettings();
}

void Editor::SelectPage(int page) {
  page_ = std::clamp(page, 0, 2);
  LayoutPanel(model_.Values(), true);
}

void Editor::LayoutPanel(const ParamValues& v, bool force) {
  const EditorLayout& L = layout_;
  const int g = selected_group_;
  const auto detect =
      static_cast<DetectMode>(Int(v[GroupParamId(g, GroupField::kDetect)]));
  const bool level = UsesGainComputer(detect);
  const bool transient = detect == DetectMode::kTransient;
  if (page_ == kPageTrigger && !level) page_ = kPageDetector;  // No trigger.
  const bool warn = SidechainMissing(v, g);
  char key[96];
  std::snprintf(key, sizeof(key), "%d %.0f %.0f %.0f %.0f %d %d %d",
                L.show_panel, L.panel.l, L.panel.t, L.panel.r, L.panel.b, warn,
                page_, transient);
  if (!force && panel_key_ == key) return;
  panel_key_ = key;
  // Controls that move or hide leave their old pixels behind unless
  // everything is redrawn.
  graphics_.SetAllControlsDirty();

  std::vector<ig::IControl*> all = {routing_,  routing_button_, group_tabs_,
                                    warning_,  page_tabs_,      scope_,
                                    sidechain_meter_};
  for (GroupFieldControl& f : group_fields_) Place(f.control, false);
  if (!L.show_panel) {
    for (ig::IControl* c : all) Place(c, false);
    return;
  }

  // Every page: its fields, then the scope under them when there's room
  // (Source also has the sidechain meter beside its fields).  The
  // Detector page is mostly the scope.
  static constexpr ScopeWant kScope[] = {ScopeWant::kIfRoom, ScopeWant::kIfRoom,
                                         ScopeWant::kFirst};
  // Transient detection's Rise takes the Threshold's place, and only it
  // uses the RMS window.
  std::vector<int> fields;
  for (const int k : page_fields_[page_]) {
    const GroupField f = group_fields_[k].field;
    if (f == (transient ? GroupField::kThreshold : GroupField::kRise)) continue;
    if (f == GroupField::kRmsWindow && !transient) continue;
    fields.push_back(k);
  }
  const int rows = static_cast<int>(fields.size() + 1) / 2;
  const PanelLayout P =
      ComputePanelLayout(L.panel, rows, kScope[page_], warn,
                         page_ == kPageSource);

  routing_->SetScale(kThumbnailScale);
  Place(routing_, P.map_thumbnail, ToIRECT(P.map));
  Place(routing_button_, !P.map_thumbnail, ToIRECT(P.map));
  Place(group_tabs_, true, ToIRECT(P.header));
  Place(warning_, P.show_warning, ToIRECT(P.warning));
  Place(page_tabs_, true, ToIRECT(P.pages));
  Place(scope_, P.show_scope, ToIRECT(P.scope));
  Place(sidechain_meter_, P.show_sc_meter, ToIRECT(P.sc_meter));
  for (size_t k = 0; k < fields.size() && k < P.cells.size(); ++k) {
    Place(group_fields_[fields[k]].control, true, ToIRECT(P.cells[k]));
  }
}

bool Editor::CopySelectedBand() {
  const MatchCurves match = model_.Match();
  Clipboard() =
      CopyBand(model_.Values(), std::max(0, model_.SelectedBand()), &match);
  return true;
}

bool Editor::PasteToSelection() {
  if (!Clipboard()) return false;
  PasteBands(static_cast<int>(BandSection::kAll), ribbon_->Selection());
  return true;
}

void Editor::PasteBands(int section, const std::vector<int>& bands) {
  if (!Clipboard() || bands.empty()) return;
  ParamValues v = model_.Values();
  const MatchCurves before = model_.Match();
  MatchCurves match = before;
  for (int b : bands) {
    PasteBand(*Clipboard(), static_cast<BandSection>(section), b, v, &match);
  }
  model_.SetValuesGesture(v);  // One undo step (the curves aren't undone).
  for (int b : bands) {
    if (!(match[b] == before[b])) model_.SetMatch(b, match[b]);
  }
}

void Editor::SelectGroup(int group) {
  selected_group_ = std::clamp(group, 0, kNumGroups - 1);
  UpdateDynamicsPanel(model_.Values());
}

void Editor::OnCardTouched(int slot) {
  touched_card_ = slot;
  const int band = std::max(0, model_.SelectedBand());
  SelectGroup(Int(model_.Values()[BandParamId(
      band, slot == 0 ? BandField::kDynGroup : BandField::kDynBGroup)]));
}

void Editor::OnBandSelected(int band) {
  if (band < 0) return;
  touched_card_ = -1;
  const ParamValues v = model_.Values();
  SelectGroup(Int(v[BandParamId(band, BandField::kDynGroup)]));
  UpdateBandEditor(v);
}

std::string Editor::Display(int param_id) const {
  WDL_String s;
  if (const iplug::IParam* p = graphics_.GetDelegate()->GetParam(param_id)) {
    p->GetDisplayWithLabel(s);
  }
  return s.Get();
}

bool Editor::SidechainMissing(const ParamValues& v, int group) const {
  return static_cast<DetectorInput>(
             Int(v[GroupParamId(group, GroupField::kInput)])) ==
             DetectorInput::kExternalSc &&
         !sc_connected_;
}

void Editor::UpdateBandEditor(const ParamValues& v) {
  const int band = std::max(0, model_.SelectedBand());
  if (band != bound_band_) {
    for (const BandFieldControl& f : band_fields_) {
      f.control->Rebind(BandParamId(band, f.field));
    }
    bound_band_ = band;
  }
  const auto type =
      static_cast<BandType>(Int(v[BandParamId(band, BandField::kType)]));
  if ((type == BandType::kMatch) != option_row_match_) PlaceOptionRow(type);
  if (option_row_match_) {
    const MatchCurve curve = model_.Match()[band];
    curve_button_->SetText(learn_ != Learn::kOff && band == learn_band_
                               ? LearnLabel()
                           : curve.loaded() ? curve.name.data()
                                            : "Load...");
  }
  const int group = Int(v[BandParamId(band, BandField::kDynGroup)]);
  const auto target =
      static_cast<DynTarget>(Int(v[BandParamId(band, BandField::kDynTarget)]));
  const SlotMapping range_mapping = DynRangeMapping(target);
  const double range =
      SlotToPhysical(range_mapping, v[BandParamId(band, BandField::kDynRange)]);
  const int group_b = Int(v[BandParamId(band, BandField::kDynBGroup)]);
  const auto target_b =
      static_cast<DynTarget>(Int(v[BandParamId(band, BandField::kDynBTarget)]));
  const SlotMapping range_b_mapping = DynRangeMapping(target_b);
  const double range_b = SlotToPhysical(
      range_b_mapping, v[BandParamId(band, BandField::kDynBRange)]);
  // Follow the selected band's group when it is reassigned: Dyn A's, or
  // Dyn B's after its card was worked.
  if (group != shown_band_group_) {
    shown_band_group_ = group;
    if (touched_card_ != 1) SelectGroup(group);
  }
  if (group_b != shown_band_group_b_) {
    shown_band_group_b_ = group_b;
    if (touched_card_ == 1) SelectGroup(group_b);
  }
  const ig::IColor color = theme::BandColor(band);
  for (const BandFieldControl& f : band_fields_) {
    bool enabled = true;
    std::optional<SlotMapping> m;
    switch (f.field) {
      case BandField::kX:
        m = SlotMappingFor(type, Slot::kX);
        break;
      case BandField::kY:
        m = SlotMappingFor(type, Slot::kY);
        break;
      case BandField::kZ:
        m = SlotMappingFor(type, Slot::kZ);
        break;
      case BandField::kDynMakeup:
        // Only meaningful against a dynamic gain on a gain-type band.
        enabled = enabled && HasDynMakeup(type) &&
                  (target == DynTarget::kGain || target_b == DynTarget::kGain);
        break;
      case BandField::kOption: {
        std::vector<std::string> labels = OptionLabels(type);
        enabled = enabled && !labels.empty();
        f.control->SetLabel(labels.empty() ? "OPTION"
                                           : Upper(OptionName(type)));
        f.control->SetMenuLabels(std::move(labels));
        break;
      }
      default:
        break;
    }
    if (f.field == BandField::kX || f.field == BandField::kY ||
        f.field == BandField::kZ) {
      enabled = enabled && m.has_value();
      static const char* const kDefaults[] = {"FREQ", "GAIN", "Q"};
      std::string label = m ? Upper(m->name)
                            : kDefaults[static_cast<int>(f.field) -
                                        static_cast<int>(BandField::kX)];
      if (label == "FORMANT GAIN") label = "GAIN";
      f.control->SetLabel(label);
    }
    f.control->SetColor(color);
    if (f.control->IsDisabled() == enabled) f.control->SetDisabled(!enabled);
    f.control->SetDetents(LevelDetentCount(v, BandParamId(band, f.field)));
  }

  // NOW: the band's current dynamic offset in its target's unit, over the
  // graph and on each card.
  const double global = v[GlobalParamId(GlobalField::kGlobalScale)] / 100.0;
  auto scale = [&](DynTarget t) {  // Global Scale applies to gains only.
    return IsGainTarget(t) ? global : 1.0;
  };
  // A Spectrum group's control is the band's own reading; a Shape has no
  // single value (the graph shows it).
  const BandLive live = model_.LiveBandState()[band];
  std::string now_a, now_b;
  // A Match band's Shape is its amount.
  const bool match = type == BandType::kMatch;
  // A Gain target at its Max is limited by the Max rather than the ratio.
  auto at_max = [](DynTarget t, float control) {
    return t == DynTarget::kGain && std::abs(control) >= 0.999f ? " (max)"
                                                                 : "";
  };
  // An assignment that can't work moves nothing (its card's alert says
  // why).
  const bool works_a = !CheckAssignment(v, band, 0).alert();
  const bool works_b = !CheckAssignment(v, band, 1).alert();
  if (works_a && range != 0.0 && (target != DynTarget::kShape || match)) {
    now_a =
        FormatSlotValue(range_mapping, live.control[0] * range * scale(target)) +
        at_max(target, live.control[0]);
  }
  if (works_b && range_b != 0.0 &&
      (target_b != DynTarget::kShape || match)) {
    now_b = FormatSlotValue(range_b_mapping,
                            live.control[1] * range_b * scale(target_b)) +
            at_max(target_b, live.control[1]);
  }
  std::string now;
  if (!now_a.empty() || !now_b.empty()) {
    now = "B" + std::to_string(band + 1) + " NOW";
    if (!now_a.empty()) now += "  " + now_a;
    if (!now_b.empty()) now += "  B: " + now_b;
  }
  now_readout_->SetStr(now.c_str());
  const int hover_group = group_tabs_->hover_group();
  cards_[0].panel->SetNow(now_a.empty() ? "" : "now " + now_a);
  cards_[1].panel->SetNow(now_b.empty() ? "" : "now " + now_b);
  cards_[0].panel->SetHighlight(!now_a.empty() && hover_group == group);
  cards_[1].panel->SetHighlight(!now_b.empty() && hover_group == group_b);
  for (Card& c : cards_) {
    c.connect->SetLabel("+ Connect to G" + std::to_string(selected_group_ + 1));
  }

  // The small tiers' label: number, type and its settings.
  std::string mini = std::to_string(band + 1) + " \xc2\xb7 " +
                     ParamTable()[BandParamId(band, BandField::kType)]
                         .enum_labels[static_cast<size_t>(type)];
  for (const auto [field, slot] : {std::pair{BandField::kX, Slot::kX},
                                   std::pair{BandField::kY, Slot::kY}}) {
    if (SlotMappingFor(type, slot)) {
      mini += "  " + Display(BandParamId(band, field));
    }
  }
  mini_label_->Set(color, mini);
  LayoutCards(v, false);
}

void Editor::UpdateDynamicsPanel(const ParamValues& v) {
  const int g = selected_group_;
  if (g != bound_group_) {
    for (const GroupFieldControl& f : group_fields_) {
      f.control->Rebind(GroupParamId(g, f.field));
    }
    bound_group_ = g;
  }
  const auto detect =
      static_cast<DetectMode>(Int(v[GroupParamId(g, GroupField::kDetect)]));
  const bool level = UsesGainComputer(detect);
  const auto sc_filter =
      static_cast<ScFilter>(Int(v[GroupParamId(g, GroupField::kScFilter)]));
  const bool has_sc_hz =
      sc_filter != ScFilter::kOff && sc_filter != ScFilter::kKWeight;
  for (const GroupFieldControl& f : group_fields_) {
    bool enabled = true;
    switch (f.field) {
      case GroupField::kHold:
      case GroupField::kThreshold:
      case GroupField::kRise:
      case GroupField::kRatio:
      case GroupField::kKnee:
      case GroupField::kHysteresis:
      case GroupField::kMode:
      case GroupField::kRmsWindow:
        enabled = level;  // The tracking modes don't use the gain computer.
        break;
      case GroupField::kScHz:
        enabled = has_sc_hz;
        break;
      default:
        break;
    }
    if (f.control->IsDisabled() == enabled) f.control->SetDisabled(!enabled);
    f.control->SetDetents(LevelDetentCount(v, GroupParamId(g, f.field)));
    if (f.field == GroupField::kRatio) {
      // One control for the Ratio and the Span it gives (D22), labeled for
      // what the group's bands use.
      const RatioUse use = GroupRatioUse(v, g);
      f.control->SetLabel(use.shows_span() ? "Span" : "Ratio");
      f.control->SetReversed(use.shows_span());
    }
  }

  warning_->SetStr(SidechainMissing(v, g)
                       ? "External SC is selected but no sidechain is "
                         "connected."
                       : "");
  LayoutPanel(v, false);
}

void Editor::Idle(const EditorIdleData& data) {
  input_meter_->AddPeaks(data.peaks.data());
  sidechain_meter_->AddPeaks(data.peaks.data() + 2);
  output_meter_->AddPeaks(data.peaks.data() + 4);
  if (data.transport_started) {
    input_meter_->ResetClip();
    sidechain_meter_->ResetClip();
    output_meter_->ResetClip();
  }
  input_meter_->SetChannelActive(0, data.in_connected[0]);
  input_meter_->SetChannelActive(1, data.in_connected[1]);
  sidechain_meter_->SetChannelActive(0, data.in_connected[2]);
  sidechain_meter_->SetChannelActive(1, data.in_connected[3]);
  output_meter_->SetChannelActive(0, data.out_connected[0]);
  output_meter_->SetChannelActive(1, data.out_connected[1]);
  sc_connected_ = data.in_connected[2] || data.in_connected[3];
  routing_->SetSidechainConnected(sc_connected_);
  routing_full_->SetSidechainConnected(sc_connected_);
  group_tabs_->SetSidechainConnected(sc_connected_);

  // Detector history and analyzer input from the audio thread.
  DetectorFrame frames[64];
  for (int n; (n = model_.PopDetectorFrames(frames, 64)) > 0;) {
    for (int i = 0; i < n; ++i) history_.Add(frames[i], model_.SampleRate());
  }
  using Source = EditorModel::AnalyzerSource;
  for (const Source source :
       {Source::kPre, Source::kPost, Source::kSidechain}) {
    SpectrumAnalyzer& analyzer = source == Source::kPost        ? post_analyzer_
                                 : source == Source::kSidechain ? sc_analyzer_
                                                                : pre_analyzer_;
    for (int n; (n = model_.PopAnalyzerSamples(
                     source, samples_.data(),
                     static_cast<int>(samples_.size()))) > 0;) {
      analyzer.AddSamples(samples_.data(), n);
      const bool input = source == Source::kPre;
      if ((input && learn_ == Learn::kReference) ||
          (source == Source::kSidechain && learn_ == Learn::kSidechain)) {
        learn_reference_.AddSamples(samples_.data(), n);
      } else if (input && (learn_ == Learn::kSidechain ||
                           learn_ == Learn::kSource)) {
        learn_source_.AddSamples(samples_.data(), n);
      }
    }
  }
  // A learning band that stops being a Match band ends its learning.
  if (learn_ != Learn::kOff &&
      static_cast<BandType>(Int(model_.Values()[BandParamId(
          learn_band_, BandField::kType)])) != BandType::kMatch) {
    learn_ = Learn::kOff;
  }
  UpdateLearn(false);

  const ParamValues v = model_.Values();
  graph_->Refresh();

  const auto now = std::chrono::steady_clock::now();
  const double dt =
      std::min(0.25, std::chrono::duration<double>(now - last_idle_).count());
  last_idle_ = now;
  const auto mode = static_cast<EqGraph::AnalyzerMode>(analyzer_mode_);
  spectrum_pre_.clear();
  spectrum_post_.clear();
  spectrum_sc_.clear();
  if (!graph_->freqs().empty()) {
    if (mode == EqGraph::AnalyzerMode::kPre ||
        mode == EqGraph::AnalyzerMode::kPreAndPost) {
      pre_analyzer_.Compute(graph_->freqs(), model_.SampleRate(),
                            tilt_db_per_octave_, dt, spectrum_pre_);
    }
    if (mode == EqGraph::AnalyzerMode::kPost ||
        mode == EqGraph::AnalyzerMode::kPreAndPost) {
      post_analyzer_.Compute(graph_->freqs(), model_.SampleRate(),
                             tilt_db_per_octave_, dt, spectrum_post_);
    }
    if (show_sc_ && sc_connected_) {
      sc_analyzer_.Compute(graph_->freqs(), model_.SampleRate(),
                           tilt_db_per_octave_, dt, spectrum_sc_);
    }
  }
  graph_->SetSpectrum(mode, spectrum_pre_, spectrum_post_, spectrum_sc_);
  sc_button_->SetOn(show_sc_);
  const float progress = model_.GainMatchProgress();
  const EditorModel::GainMatchResult match = model_.LastGainMatch();
  if (match.count != match_count_) {
    // A new result shows for a few seconds (not one from before the
    // editor opened).
    if (match_count_ >= 0) match_shown_until_ = now + std::chrono::seconds(4);
    match_count_ = match.count;
  }
  char match_label[40];
  if (progress >= 0.f) {
    std::snprintf(match_label, sizeof(match_label),
                  progress > 0.f ? "MATCHING %.0f%%" : "MATCHING: PLAY AUDIO",
                  100.f * progress);
  } else if (now < match_shown_until_) {
    std::snprintf(match_label, sizeof(match_label), "OUTPUT %+.1f dB%s",
                  match.change_db, match.limited ? " (LIMIT)" : "");
  } else {
    std::snprintf(match_label, sizeof(match_label), "GAIN MATCH");
  }
  match_button_->SetLabel(match_label);
  match_button_->SetOn(progress >= 0.f);
  UpdateBandEditor(v);
  UpdateDynamicsPanel(v);
}

}  // namespace eeq
