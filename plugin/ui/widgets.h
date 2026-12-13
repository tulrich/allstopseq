#ifndef ALLSTOPSEQ_PLUGIN_UI_WIDGETS_H_
#define ALLSTOPSEQ_PLUGIN_UI_WIDGETS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "Controls/ICornerResizerControl.h"
#include "IControl.h"
#include "model/editor_layout.h"
#include "plugin/ui/drawn_state.h"
#include "plugin/ui/editor_model.h"
#include "plugin/ui/theme.h"

namespace eeq {

// Small controls for the editor layout (ABOUT.md section 4).

// A panel background with an optional title.  A solid panel (the dynamics
// drawer) is opaque and swallows clicks so they don't reach what's under it.
class Panel final : public iplug::igraphics::IControl {
 public:
  explicit Panel(const iplug::igraphics::IRECT& bounds, const char* title = "")
      : IControl(bounds), title_(title) {
    mIgnoreMouse = true;
  }
  void SetSolid(bool solid) {
    solid_ = solid;
    mIgnoreMouse = !solid;
  }
  void Draw(iplug::igraphics::IGraphics& g) override {
    if (solid_) {
      g.FillRoundRect(iplug::igraphics::IColor(90, 0, 0, 0),
                      mRECT.GetTranslated(0.f, 4.f), 5.f);
      g.FillRoundRect(theme::kPanel, mRECT, 4.f);
      g.DrawRoundRect(theme::kBorder, mRECT, 4.f);
    } else {
      g.FillRoundRect(theme::kPanel.WithOpacity(0.6f), mRECT, 4.f);
    }
    if (*title_) {
      g.DrawText(theme::Text(theme::kSmall, theme::kTextDim), title_,
                 mRECT.GetFromTop(16.f).GetHPadded(-6.f));
    }
  }
  void OnMouseDown(float, float, const iplug::igraphics::IMouseMod&) override {}

 private:
  const char* title_;
  bool solid_ = false;
};

// A clickable text button.
class TextButton final : public iplug::igraphics::IControl {
 public:
  enum class Style { kBox, kOutline, kGhost };

  TextButton(const iplug::igraphics::IRECT& bounds, std::string label,
             std::function<void()> on_click, Style style = Style::kBox)
      : IControl(bounds),
        label_(std::move(label)),
        on_click_(std::move(on_click)),
        style_(style) {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
  }

  void SetLabel(const std::string& label) {
    if (label != label_) {
      label_ = label;
      SetDirty(false);
    }
  }
  // A toggle's state: on draws lit.
  void SetOn(bool on) {
    if (on != on_) {
      on_ = on;
      SetDirty(false);
    }
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const bool hover = mMouseIsOver && !IsDisabled();
    switch (style_) {
      case Style::kBox:
        g.FillRoundRect(hover ? theme::kPanelRaised : theme::kPanel, mRECT,
                        3.f);
        g.DrawRoundRect(on_ ? theme::kOn.WithOpacity(0.6f) : theme::kBorder,
                        mRECT, 3.f);
        break;
      case Style::kOutline:
        if (hover) g.FillRoundRect(theme::kPanelRaised, mRECT, 3.f);
        g.DrawRoundRect(theme::kBorder, mRECT, 3.f);
        break;
      case Style::kGhost:
        if (hover) g.FillRoundRect(theme::kPanelRaised, mRECT, 3.f);
        break;
    }
    g.DrawText(
        theme::Text(style_ == Style::kGhost ? theme::kValue : theme::kSmall,
                    on_     ? theme::kOn
                    : hover ? theme::kText
                            : theme::kTextDim,
                    ig::EAlign::Center),
        label_.c_str(), mRECT);
  }
  void OnMouseDown(float, float, const iplug::igraphics::IMouseMod&) override {
    if (on_click_) on_click_();
  }
  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    IControl::OnMouseOver(x, y, mod);
    SetDirty(false);
  }
  void OnMouseOut() override {
    IControl::OnMouseOut();
    SetDirty(false);
  }

 private:
  std::string label_;
  std::function<void()> on_click_;
  Style style_;
  bool on_ = false;
};

// A "LABEL [ text ▾ ]" field that opens a menu of actions (e.g. a Match
// band's curve: load, learn, invert, clear), built when it opens.
// on_choose gets the chosen item's tag.
class MenuButton final : public iplug::igraphics::IControl {
 public:
  struct Item {
    std::string text;  // Empty: a separator.
    int tag = 0;
    bool enabled = true;
    bool checked = false;
  };

  MenuButton(const iplug::igraphics::IRECT& bounds, std::string label,
             float label_width, std::function<std::vector<Item>()> items,
             std::function<void(int)> on_choose)
      : IControl(bounds),
        label_(std::move(label)),
        label_width_(label_width),
        items_(std::move(items)),
        on_choose_(std::move(on_choose)),
        menu_("") {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
  }

  void SetText(const std::string& text) {
    if (text != text_) {
      text_ = text;
      SetDirty(false);
    }
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const ig::IRECT box = mRECT.GetReducedFromLeft(label_width_);
    g.DrawText(theme::Text(theme::kSmall, theme::kTextDim), label_.c_str(),
               mRECT.GetFromLeft(label_width_));
    g.FillRoundRect(mMouseIsOver ? theme::kPanelRaised : theme::kPanel, box,
                    3.f);
    g.DrawRoundRect(theme::kBorder, box, 3.f);
    const float x = box.R - 9.f, y = box.MH();
    g.FillTriangle(theme::kTextDim, x - 3.f, y - 1.5f, x + 3.f, y - 1.5f, x,
                   y + 2.f);
    const ig::IRECT text_rect = box.GetPadded(-6.f).GetReducedFromRight(8.f);
    const ig::IText text = theme::Text(theme::kValue);
    // Shortened with an ellipsis to fit.
    std::string shown = text_;
    ig::IRECT measured;
    while (shown.size() > 1 &&
           g.MeasureText(text, (shown + "\xe2\x80\xa6").c_str(), measured) >
               text_rect.W()) {
      shown.pop_back();
      while (!shown.empty() &&
             (static_cast<unsigned char>(shown.back()) & 0xC0) == 0x80)
        shown.pop_back();
      if (!shown.empty() &&
          (static_cast<unsigned char>(shown.back()) & 0xC0) == 0xC0)
        shown.pop_back();
    }
    if (shown != text_) shown += "\xe2\x80\xa6";
    g.DrawText(text, shown.c_str(), text_rect);
  }

  void OnMouseDown(float, float, const iplug::igraphics::IMouseMod&) override {
    namespace ig = iplug::igraphics;
    menu_.Clear();
    for (const Item& item : items_()) {
      if (item.text.empty()) {
        menu_.AddSeparator();
        continue;
      }
      const int flags =
          (item.enabled ? 0 : ig::IPopupMenu::Item::kDisabled) |
          (item.checked ? ig::IPopupMenu::Item::kChecked : 0);
      menu_.AddItem(new ig::IPopupMenu::Item(item.text.c_str(), flags,
                                             item.tag));
    }
    GetUI()->CreatePopupMenu(*this, menu_,
                             mRECT.GetReducedFromLeft(label_width_));
  }

  void OnPopupMenuSelection(iplug::igraphics::IPopupMenu* menu,
                            int) override {
    if (!menu || !menu->GetChosenItem()) return;
    if (on_choose_) on_choose_(menu->GetChosenItem()->GetTag());
  }

  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    IControl::OnMouseOver(x, y, mod);
    SetDirty(false);
  }
  void OnMouseOut() override {
    IControl::OnMouseOut();
    SetDirty(false);
  }

 private:
  std::string label_;
  float label_width_;
  std::function<std::vector<Item>()> items_;
  std::function<void(int)> on_choose_;
  std::string text_;
  iplug::igraphics::IPopupMenu menu_;
};

// A foldable section title in the dynamics panel: click to fold or unfold.
// Folded, it shows a one-line summary instead of its fields.
class SectionHeader final : public iplug::igraphics::IControl {
 public:
  SectionHeader(const iplug::igraphics::IRECT& bounds, const char* title,
                std::function<void()> on_toggle)
      : IControl(bounds), title_(title), on_toggle_(std::move(on_toggle)) {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
  }

  bool open() const { return open_; }
  void SetOpen(bool open) {
    if (open != open_) {
      open_ = open;
      SetDirty(false);
    }
  }
  void SetSummary(const std::string& summary) {
    if (summary != summary_) {
      summary_ = summary;
      SetDirty(false);
    }
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const float x = mRECT.L + 3.f, y = mRECT.MH() - 1.f;
    if (open_) {
      g.FillTriangle(theme::kAccent, x - 3.f, y - 1.5f, x + 3.f, y - 1.5f, x,
                     y + 2.5f);
    } else {
      g.FillTriangle(theme::kAccent, x - 1.5f, y - 3.f, x - 1.5f, y + 3.f,
                     x + 2.5f, y);
    }
    ig::IRECT text = mRECT.GetReducedFromLeft(10.f);
    g.DrawText(theme::Text(theme::kSmall, theme::kAccent), title_, text);
    if (!open_ && !summary_.empty()) {
      g.DrawText(theme::Text(theme::kSmall, theme::kTextDim, ig::EAlign::Far),
                 summary_.c_str(), text);
    }
    g.DrawLine(theme::kBorder, mRECT.L, mRECT.B - 0.5f, mRECT.R,
               mRECT.B - 0.5f);
  }
  void OnMouseDown(float, float, const iplug::igraphics::IMouseMod&) override {
    if (on_toggle_) on_toggle_();
  }

 private:
  const char* title_;
  std::function<void()> on_toggle_;
  bool open_ = true;
  std::string summary_;
};

// The background of a Dyn A / Dyn B assignment card: its title, the
// current offset ("now -3.2 dB") and a highlight while its group is
// hovered.
class CardPanel final : public iplug::igraphics::IControl {
 public:
  CardPanel(const iplug::igraphics::IRECT& bounds, const char* title)
      : IControl(bounds), title_(title) {
    mIgnoreMouse = true;
  }
  void SetNow(const std::string& now) {
    if (now != now_) {
      now_ = now;
      SetDirty(false);
    }
  }
  void SetHighlight(bool on) {
    if (on != highlight_) {
      highlight_ = on;
      SetDirty(false);
    }
  }
  // Room kept at the right of the title row (for the disconnect button).
  void SetTitleInsetRight(float inset) { inset_ = inset; }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    g.FillRoundRect(theme::kPanel.WithOpacity(0.6f), mRECT, 4.f);
    g.DrawRoundRect(highlight_ ? theme::kText : theme::kBorder, mRECT, 4.f);
    const ig::IRECT row =
        mRECT.GetPadded(-7.f).GetFromTop(13.f).GetReducedFromRight(inset_);
    g.DrawText(theme::Text(theme::kSmall, theme::kTextDim), title_, row);
    g.DrawText(theme::Text(theme::kSmall, theme::kTextDim, ig::EAlign::Far),
               now_.c_str(), row);
  }

 private:
  const char* title_;
  std::string now_;
  bool highlight_ = false;
  float inset_ = 0.f;
};

// A small status mark beside a Dyn card's title (D25): an amber warning
// triangle when the assignment can't work, a dim "i" when it works but
// probably not as meant; hover (or help mode) says why.  Hidden when all's
// well.
class AlertIcon final : public iplug::igraphics::IControl {
 public:
  enum class Level { kNone, kNote, kAlert };
  explicit AlertIcon(const iplug::igraphics::IRECT& bounds)
      : IControl(bounds) {}
  void Set(Level level, const std::string& message) {
    if (level == level_ && message == message_) return;
    level_ = level;
    message_ = message;
    SetTooltip(message_.c_str());
    SetDirty(false);
  }
  Level level() const { return level_; }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    if (level_ == Level::kNone) return;
    const float cx = mRECT.MW(), cy = mRECT.MH();
    const float r = std::min(mRECT.W(), mRECT.H()) * 0.5f - 0.5f;
    const ig::IText text = theme::Text(10.f, theme::kBackground,
                                       ig::EAlign::Center);
    if (level_ == Level::kAlert) {
      g.FillTriangle(theme::kCaution, cx, cy - r, cx + r * 1.1f, cy + r * 0.85f,
                     cx - r * 1.1f, cy + r * 0.85f);
      g.DrawText(text, "!", ig::IRECT(cx - r, cy - r * 0.55f, cx + r,
                                      cy + r * 0.95f));
    } else {
      g.FillCircle(theme::kTextDim, cx, cy, r);
      g.DrawText(text, "i", mRECT);
    }
  }
  void OnMouseDown(float, float, const iplug::igraphics::IMouseMod&) override {
  }

 private:
  Level level_ = Level::kNone;
  std::string message_;
};

// The band strip's left panel: background plus "● Band n" over the info
// column.
class StripPanel final : public iplug::igraphics::IControl {
 public:
  // The band's badge: its color and number, left of its type.
  static constexpr float kBadgeWidth = 30.f;

  StripPanel(const iplug::igraphics::IRECT& bounds, EditorModel& model)
      : IControl(bounds), model_(model) {
    mIgnoreMouse = true;
  }
  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    g.FillRoundRect(theme::kPanel.WithOpacity(0.6f), mRECT, 4.f);
    const int band = std::max(0, model_.SelectedBand());
    const ig::IRECT badge = mRECT.GetPadded(-8.f)
                                .GetFromTop(kRowHeight)
                                .GetFromLeft(kBadgeWidth - 4.f);
    g.FillRoundRect(theme::BandColor(band), badge, 4.f);
    g.DrawText(theme::Text(theme::kName, theme::kBackground, ig::EAlign::Center),
               std::to_string(band + 1).c_str(), badge);
    // Which part of a split the band shapes.
    if (split_) {
      g.DrawText(theme::Text(theme::kSmall, theme::kGain, ig::EAlign::Far),
                 band < kSplitBands ? "SPLIT" : "RESIDUAL",
                 mRECT.GetPadded(-6.f).GetFromTop(14.f));
    }
  }
  bool IsDirty() override {
    const int band = model_.SelectedBand();
    const bool split =
        static_cast<OutputMode>(std::lround(
            model_.Values()[GlobalParamId(GlobalField::kOutputMode)])) !=
        OutputMode::kNormal;
    if (band != shown_ || split != split_) {
      shown_ = band;
      split_ = split;
      return true;
    }
    return IControl::IsDirty();
  }

 private:
  EditorModel& model_;
  int shown_ = -2;
  bool split_ = false;
};

// The dynamics groups as tabs, G1 to G4: each with its shape, name, detect
// mode (L Level, T Transient, V Vowel, P Pitch, S Spectrum), live D (blue, filling from
// the left) and the gain its bands apply now (yellow, from the middle along
// the bottom).  Click one to edit it.  Under the tabs, the selected group's
// detect mode and input, and its D.
class GroupTabs final : public iplug::igraphics::IControl {
 public:
  static constexpr float kTabHeight = 36.f;
  static constexpr float kSummaryHeight = 18.f;
  static_assert(kTabHeight + 2.f + kSummaryHeight == kGroupTabsHeight);

  GroupTabs(const iplug::igraphics::IRECT& bounds, EditorModel& model,
            const int& group, std::function<void(int)> select,
            std::function<bool(int)> active, std::function<float(int)> gain_db)
      : IControl(bounds),
        model_(model),
        group_(group),
        select_(std::move(select)),
        active_(std::move(active)),
        gain_db_(std::move(gain_db)) {
    mDblAsSingleClick = true;
    SetTooltip(
        "Dynamics groups: click one to edit it. Its shape marks it in the "
        "routing map, on the band cards and on the graph.");
  }

  void SetSidechainConnected(bool connected) { sc_connected_ = connected; }
  int hover_group() const { return hover_; }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const ParamValues v = model_.Values();
    const GroupControls d = model_.LiveControls();
    static const char* const kDetect[] = {"L", "T", "V", "P", "S"};
    for (int i = 0; i < kNumGroups; ++i) {
      const ig::IRECT tab = Tab(i);
      const bool sel = i == group_;
      const bool active = active_ && active_(i);
      const float a = active ? 1.f : 0.55f;
      g.FillRoundRect(sel ? theme::kPanelRaised
                      : hover_ == i ? theme::kPanelRaised.WithOpacity(0.6f)
                                    : theme::kPanel,
                      tab, 4.f);
      const float dw =
          static_cast<float>(std::clamp(d[i], 0.0, 1.0)) * tab.W();
      if (dw > 0.5f) {
        g.FillRoundRect((active ? theme::kAccent : theme::kTextDim)
                            .WithOpacity(active ? 0.3f : 0.15f),
                        tab.GetFromLeft(dw), 4.f);
      }
      g.DrawRoundRect(sel ? theme::kAccent : theme::kBorder, tab, 4.f, nullptr,
                      sel ? 1.5f : 1.f);
      const float cy = tab.MH();
      theme::FillGroupGlyph(g, i, tab.L + 11.f, cy, 4.5f,
                            theme::kText.WithOpacity(a));
      const std::string name = "G" + std::to_string(i + 1);
      g.DrawText(theme::Text(theme::kName, theme::kText.WithOpacity(a)),
                 name.c_str(),
                 ig::IRECT(tab.L + 19.f, cy - 8.f, tab.L + 42.f, cy + 8.f));
      const int input = Int(v[GroupParamId(i, GroupField::kInput)]);
      if (input == 2 && !sc_connected_) {
        const float tx = tab.R - 13.f;
        g.DrawTriangle(theme::kCaution, tx + 4.f, cy - 4.f, tx + 8.5f,
                       cy + 4.f, tx - 0.5f, cy + 4.f);
      } else {
        const int detect =
            std::clamp(Int(v[GroupParamId(i, GroupField::kDetect)]), 0, 4);
        g.DrawText(theme::Text(theme::kValue, theme::kTextDim, ig::EAlign::Far),
                   kDetect[detect],
                   ig::IRECT(tab.L + 40.f, cy - 8.f, tab.R - 7.f, cy + 8.f));
      }
      const float u =
          active && gain_db_ ? std::clamp(gain_db_(i) / 24.f, -1.f, 1.f) : 0.f;
      if (std::abs(u) > 0.01f) {
        const float l = tab.L + 5.f, r = tab.R - 5.f;
        const float mid = 0.5f * (l + r), gx = mid + u * 0.5f * (r - l);
        g.FillRect(theme::kGain, ig::IRECT(std::min(mid, gx), tab.B - 3.5f,
                                           std::max(mid, gx), tab.B - 1.5f));
      }
    }
    // The selected group's summary.
    const auto label = [&](GroupField f) {
      const int id = GroupParamId(group_, f);
      const ParamSpec& spec = ParamTable()[id];
      const int i = Int(v[id]);
      return i >= 0 && i < static_cast<int>(spec.enum_labels.size())
                 ? spec.enum_labels[i]
                 : std::string();
    };
    const ig::IRECT summary =
        mRECT.GetFromBottom(kSummaryHeight).GetHPadded(-2.f);
    char dtext[24];
    std::snprintf(dtext, sizeof(dtext), "D %d%%",
                  static_cast<int>(d[group_] * 100.0 + 0.5));
    g.DrawText(theme::Text(theme::kValue, theme::kAccent, ig::EAlign::Far),
               dtext, summary);
    const std::string text = "G" + std::to_string(group_ + 1) + "  " +
                             label(GroupField::kDetect) + " \xc2\xb7 " +
                             label(GroupField::kInput);
    g.DrawText(theme::Text(theme::kValue, theme::kTextDim), text.c_str(),
               summary.GetReducedFromRight(52.f));
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod&) override {
    const int i = TabAt(x, y);
    if (i >= 0 && select_) select_(i);
    SetDirty(false);
  }
  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    IControl::OnMouseOver(x, y, mod);
    hover_ = TabAt(x, y);
  }
  void OnMouseOut() override {
    IControl::OnMouseOut();
    hover_ = -1;
  }
  // Follows the settings, the selection, hovering, each group's live D and
  // the applied gains.
  bool IsDirty() override {
    std::array<int, kNumGroups * 3> live{};
    const GroupControls d = model_.LiveControls();
    for (int i = 0; i < kNumGroups; ++i) {
      live[i * 3] = static_cast<int>(std::lround(d[i] * 200.0));
      live[i * 3 + 1] = active_ && active_(i) ? 1 : 0;
      live[i * 3 + 2] =
          gain_db_ ? static_cast<int>(std::lround(gain_db_(i) * 4.f)) : 0;
    }
    const bool changed =
        drawn_.Changed({model_.Values(), group_, hover_, live, sc_connected_});
    return changed || IControl::IsDirty();
  }

 private:
  static int Int(double x) { return static_cast<int>(std::lround(x)); }
  iplug::igraphics::IRECT Tab(int i) const {
    return mRECT.GetFromTop(kTabHeight)
        .SubRectHorizontal(kNumGroups, i)
        .GetHPadded(i == 0 || i == kNumGroups - 1 ? -1.f : -2.f);
  }
  int TabAt(float x, float y) const {
    for (int i = 0; i < kNumGroups; ++i) {
      if (Tab(i).GetHPadded(2.f).Contains(x, y)) return i;
    }
    return -1;
  }

  EditorModel& model_;
  const int& group_;
  std::function<void(int)> select_;
  std::function<bool(int)> active_;
  std::function<float(int)> gain_db_;
  bool sc_connected_ = false;
  int hover_ = -1;
  DrawnState<std::tuple<ParamValues, int, int, std::array<int, kNumGroups * 3>,
                        bool>>
      drawn_;
};

// A row of page tabs (segmented control): click one to show its page.
// A disabled page draws dimmed and can't be chosen.
class PageTabs final : public iplug::igraphics::IControl {
 public:
  PageTabs(const iplug::igraphics::IRECT& bounds,
           std::vector<std::string> labels, const int& page,
           std::function<void(int)> select,
           std::function<bool(int)> enabled = nullptr)
      : IControl(bounds),
        labels_(std::move(labels)),
        page_(page),
        select_(std::move(select)),
        enabled_(std::move(enabled)) {
    mDblAsSingleClick = true;
  }
  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const int n = static_cast<int>(labels_.size());
    g.FillRoundRect(theme::kBackground.WithOpacity(0.5f), mRECT, 4.f);
    for (int i = 0; i < n; ++i) {
      const ig::IRECT tab = mRECT.SubRectHorizontal(n, i).GetPadded(-2.f);
      const bool sel = i == page_;
      const bool on = Enabled(i);
      if (sel) {
        g.FillRoundRect(theme::kPanelRaised, tab, 3.f);
        g.DrawRoundRect(theme::kBorder, tab, 3.f);
      } else if (hover_ == i && on) {
        g.FillRoundRect(theme::kPanelRaised.WithOpacity(0.5f), tab, 3.f);
      }
      g.DrawText(theme::Text(theme::kSmall,
                             !on   ? theme::kTextDim.WithOpacity(0.5f)
                             : sel ? theme::kAccent
                                   : theme::kTextDim,
                             ig::EAlign::Center),
                 labels_[i].c_str(), tab);
    }
  }
  void OnMouseDown(float x, float, const iplug::igraphics::IMouseMod&) override {
    const int i = At(x);
    if (i >= 0 && Enabled(i) && select_) select_(i);
    SetDirty(false);
  }
  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    IControl::OnMouseOver(x, y, mod);
    hover_ = At(x);
  }
  void OnMouseOut() override {
    IControl::OnMouseOut();
    hover_ = -1;
  }
  bool IsDirty() override {
    std::vector<bool> on;
    for (int i = 0; i < static_cast<int>(labels_.size()); ++i) {
      on.push_back(Enabled(i));
    }
    const bool changed = drawn_.Changed({page_, hover_, on});
    return changed || IControl::IsDirty();
  }

 private:
  bool Enabled(int i) const { return !enabled_ || enabled_(i); }
  int At(float x) const {
    const int n = static_cast<int>(labels_.size());
    if (n == 0 || mRECT.W() <= 0.f) return -1;
    return std::clamp(static_cast<int>((x - mRECT.L) / mRECT.W() * n), 0,
                      n - 1);
  }

  std::vector<std::string> labels_;
  const int& page_;
  std::function<void(int)> select_;
  std::function<bool(int)> enabled_;
  int hover_ = -1;
  DrawnState<std::tuple<int, int, std::vector<bool>>> drawn_;
};

// Help mode: covers the window, so a click or tap on anything shows what it
// does (its tooltip) in a bubble instead of working it.  A banner at the top
// says how to finish: tap it, or the help button.
class HelpOverlay final : public iplug::igraphics::IControl {
 public:
  struct Help {
    std::string text;
    iplug::igraphics::IRECT target;  // What the help is about.
  };

  HelpOverlay(const iplug::igraphics::IRECT& bounds,
              std::function<Help(float, float)> lookup,
              std::function<void()> on_exit)
      : IControl(bounds), lookup_(std::move(lookup)),
        on_exit_(std::move(on_exit)) {
    mDblAsSingleClick = true;
  }
  void SetExitRect(const iplug::igraphics::IRECT& r) { exit_ = r; }
  void Clear() { help_ = {}; }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    g.FillRect(ig::IColor(40, 0, 0, 0), mRECT);
    if (!help_.text.empty()) {
      g.DrawRoundRect(theme::kAccent, help_.target.GetPadded(2.f), 4.f, nullptr,
                      2.f);
      g.FillRoundRect(ig::IColor(120, 0, 0, 0), bubble_.GetTranslated(0, 4),
                      7.f);
      g.FillRoundRect(theme::kPanelRaised, bubble_, 6.f);
      g.DrawRoundRect(theme::kAccent, bubble_, 6.f);
      g.DrawMultiLineText(theme::Text(theme::kValue, theme::kText,
                                      ig::EAlign::Near, ig::EVAlign::Top),
                          help_.text.c_str(), bubble_.GetPadded(-10.f));
    }
    const ig::IRECT banner = Banner();
    g.FillRoundRect(theme::kAccent, banner, 6.f);
    g.DrawText(theme::Text(theme::kValue, theme::kBackground, ig::EAlign::Center),
               "HELP: tap anything to see what it does. Tap here to finish.",
               banner);
  }
  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod&) override {
    if (Banner().Contains(x, y) || exit_.Contains(x, y)) {
      if (on_exit_) on_exit_();
      return;
    }
    help_ = lookup_ ? lookup_(x, y) : Help{};
    if (help_.text.empty()) {
      help_.text = "Nothing to explain here.";
      help_.target = iplug::igraphics::IRECT(x - 6, y - 6, x + 6, y + 6);
    }
    // The bubble beside the target, kept in the window; its height from
    // the text's length (about 5 pt per character, 16 pt lines, with a
    // little slack for word breaks).
    const float w = std::min(340.f, mRECT.W() - 16.f);
    const float chars_per_line = std::max(10.f, (w - 20.f) / 5.f);
    const float lines = std::ceil(static_cast<float>(help_.text.size()) /
                                  chars_per_line * 1.08f);
    const float h = std::min(mRECT.H() - 60.f, 24.f + lines * 16.f);
    const auto& t = help_.target;
    float l = t.R + 10.f;
    if (l + w > mRECT.R - 8.f) l = t.L - 10.f - w;
    l = std::clamp(l, mRECT.L + 8.f, mRECT.R - 8.f - w);
    const float top = std::clamp(t.T, mRECT.T + 48.f, mRECT.B - 8.f - h);
    bubble_ = iplug::igraphics::IRECT(l, top, l + w, top + h);
    SetDirty(false);
  }

 private:
  iplug::igraphics::IRECT Banner() const {
    const float w = std::min(560.f, mRECT.W() - 16.f);
    return iplug::igraphics::IRECT(mRECT.MW() - w / 2.f, mRECT.T + 6.f,
                                   mRECT.MW() + w / 2.f, mRECT.T + 38.f);
  }

  std::function<Help(float, float)> lookup_;
  std::function<void()> on_exit_;
  iplug::igraphics::IRECT exit_;
  Help help_;
  iplug::igraphics::IRECT bubble_;
};

// A window-wide backdrop for a full-size view (the routing map): dims the
// editor, draws the view's panel with its title, and closes the view on a
// click outside the panel.
class Overlay final : public iplug::igraphics::IControl {
 public:
  Overlay(const iplug::igraphics::IRECT& bounds, const char* title,
          std::function<void()> on_close)
      : IControl(bounds), title_(title), on_close_(std::move(on_close)) {}
  void SetPanel(const iplug::igraphics::IRECT& panel) { panel_ = panel; }
  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    g.FillRect(ig::IColor(150, 0, 0, 0), mRECT);
    g.FillRoundRect(ig::IColor(110, 0, 0, 0), panel_.GetTranslated(0.f, 6.f),
                    8.f);
    g.FillRoundRect(theme::kPanel, panel_, 6.f);
    g.DrawRoundRect(theme::kBorder, panel_, 6.f);
    g.DrawText(theme::Text(theme::kName, theme::kText),
               title_, panel_.GetFromTop(44.f).GetHPadded(-16.f));
  }
  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod&) override {
    if (!panel_.Contains(x, y) && on_close_) on_close_();
  }

 private:
  const char* title_;
  std::function<void()> on_close_;
  iplug::igraphics::IRECT panel_;
};

// The compact tier's drawer handle: each group's shape and live D, and
// "DYNAMICS"; click to open or close the dynamics drawer.
class DrawerTab final : public iplug::igraphics::IControl {
 public:
  DrawerTab(const iplug::igraphics::IRECT& bounds, EditorModel& model,
            std::function<bool(int)> group_active,
            std::function<void()> on_click)
      : IControl(bounds),
        model_(model),
        group_active_(std::move(group_active)),
        on_click_(std::move(on_click)) {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
    SetTooltip("Dynamics: click to open or close the routing and groups.");
  }
  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    g.FillRoundRect(mMouseIsOver ? theme::kPanelRaised : theme::kPanel, mRECT,
                    4.f);
    g.DrawRoundRect(theme::kBorder, mRECT, 4.f);
    const GroupControls d = model_.LiveControls();
    float y = mRECT.MH() - 70.f;
    for (int i = 0; i < kNumGroups; ++i) {
      const float a = group_active_ && group_active_(i) ? 1.f : 0.4f;
      theme::FillGroupGlyph(g, i, mRECT.MW(), y + 4.f, 4.f,
                            theme::kText.WithOpacity(a));
      const ig::IRECT bar(mRECT.MW() - 1.5f, y + 11.f, mRECT.MW() + 1.5f,
                          y + 29.f);
      g.FillRoundRect(theme::kPanelRaised, bar, 1.f);
      g.FillRect(theme::kAccent.WithOpacity(a),
                 bar.GetFromBottom(
                     static_cast<float>(std::clamp(d[i], 0.0, 1.0) * bar.H())));
      y += 36.f;
    }
    ig::IText text =
        theme::Text(theme::kSmall, theme::kTextDim, ig::EAlign::Center);
    text.mAngle = -90.f;
    g.DrawText(text, "DYNAMICS",
               ig::IRECT(mRECT.L, y + 6.f, mRECT.R, y + 66.f));
  }
  void OnMouseDown(float, float, const iplug::igraphics::IMouseMod&) override {
    if (on_click_) on_click_();
  }
  // Follows each group's live D (to the bar's pixels) and use.
  bool IsDirty() override {
    std::array<int, kNumGroups> shown{};
    const GroupControls d = model_.LiveControls();
    for (int i = 0; i < kNumGroups; ++i) {
      shown[i] = static_cast<int>(std::lround(std::clamp(d[i], 0.0, 1.0) * 18.0));
      if (group_active_ && group_active_(i)) shown[i] += 1000;
    }
    const bool changed = drawn_.Changed({shown, mMouseIsOver});
    return changed || IControl::IsDirty();
  }

 private:
  EditorModel& model_;
  std::function<bool(int)> group_active_;
  std::function<void()> on_click_;
  DrawnState<std::tuple<std::array<int, kNumGroups>, bool>> drawn_;
};

// The window's resize grip: diagonal ridges in the bottom-right corner.
class GripResizer final : public iplug::igraphics::ICornerResizerControl {
 public:
  GripResizer(const iplug::igraphics::IRECT& graphics_bounds, float size)
      : ICornerResizerControl(graphics_bounds, size) {
    SetTooltip("Drag to resize; double-click for the default size.");
  }
  void Draw(iplug::igraphics::IGraphics& g) override {
    const iplug::igraphics::IColor c =
        GetMouseIsOver() ? theme::kText : theme::kTextDim;
    const float r = mRECT.R - 3.f, b = mRECT.B - 3.f;
    for (const float k : {4.f, 8.f, 12.f}) {
      g.DrawLine(c, r - k, b, r, b - k, nullptr, 1.5f);
    }
  }
};

// The selected band's name and settings over the graph's corner, for the
// small tiers that hide the band strip.
class MiniLabel final : public iplug::igraphics::IControl {
 public:
  explicit MiniLabel(const iplug::igraphics::IRECT& bounds) : IControl(bounds) {
    mIgnoreMouse = true;
  }
  void Set(const iplug::igraphics::IColor& color, const std::string& text) {
    if (text != text_ || color_ != color) {
      text_ = text;
      color_ = color;
      SetDirty(false);
    }
  }
  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    if (text_.empty()) return;
    float w = 0.f;
    {
      ig::IRECT measured;
      g.MeasureText(theme::Text(theme::kSmall), text_.c_str(), measured);
      w = measured.W();
    }
    const ig::IRECT pill(mRECT.L, mRECT.T,
                         std::min(mRECT.R, mRECT.L + w + 26.f), mRECT.B);
    g.FillRoundRect(theme::kPanel.WithOpacity(0.85f), pill, 3.f);
    g.FillCircle(color_, pill.L + 9.f, pill.MH(), 4.f);
    g.DrawText(theme::Text(theme::kSmall), text_.c_str(),
               pill.GetReducedFromLeft(18.f));
  }

 private:
  std::string text_;
  iplug::igraphics::IColor color_;
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_UI_WIDGETS_H_
