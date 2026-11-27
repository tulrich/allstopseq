#ifndef EVERYTHINGEQ_PLUGIN_UI_PRESET_BAR_H_
#define EVERYTHINGEQ_PLUGIN_UI_PRESET_BAR_H_

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "IControl.h"
#include "plugin/ui/editor_model.h"
#include "plugin/ui/param_field.h"
#include "plugin/ui/theme.h"

namespace eeq {

// The preset bar (ABOUT.md section 4): the current preset's name (with "*" once
// the settings differ from it) opening the preset menu, A/B compare (switch,
// copy to the other slot) and Undo/Redo.  The menu lists the factory and user
// presets (in a submenu per category or user subfolder) and has Save, Save As, Rename and Show Presets Folder; names are
// typed in place.
class PresetBar final : public iplug::igraphics::IControl {
 public:
  // A/B and Undo/Redo buttons beside the name (hidden in the small
  // layouts).
  void SetShowUndo(bool show) { show_undo_ = show; }
  PresetBar(const iplug::igraphics::IRECT& bounds, EditorModel& model)
      : IControl(bounds), model_(model), menu_("") {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
    SetTextEntryLength(64);
    SetTooltip(kTooltip);
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    // Name and menu affordance.
    const ig::IRECT box = NameRect();
    DrawBox(g, box, hover_ == kName);
    const float x = box.R - 9.f, y = box.MH();
    g.FillTriangle(theme::kTextDim, x - 3.f, y - 1.5f, x + 3.f, y - 1.5f, x,
                   y + 2.f);
    const PresetRef ref = model_.CurrentPreset();
    const std::string name = ref.name.empty() ? "No Preset" : ref.name;
    const ig::IText text = theme::Text(
        theme::kValue, ref.name.empty() ? theme::kTextDim : theme::kText);
    const ig::IRECT text_rect = box.GetPadded(-6.f).GetReducedFromRight(8.f);
    g.DrawText(
        text,
        ParamField::Fit(g, text, name + (modified_ ? " *" : ""), text_rect.W())
            .c_str(),
        text_rect);
    // A/B: the active slot lit; copy to the other.
    if (show_undo_) {
      const int slot = model_.CompareSlot();
      const ig::IRECT ab = AbRect();
      DrawBox(g, ab, hover_ == kAb);
      for (int i = 0; i < 2; ++i) {
        g.DrawText(theme::Text(theme::kValue,
                               i == slot ? theme::kAccent : theme::kTextDim,
                               ig::EAlign::Center),
                   i ? "B" : "A", ab.SubRectHorizontal(2, i));
      }
      const ig::IRECT copy = CopyRect();
      DrawBox(g, copy, hover_ == kCopy);
      g.DrawText(theme::Text(theme::kSmall,
                             hover_ == kCopy ? theme::kText : theme::kTextDim,
                             ig::EAlign::Center),
                 "COPY", copy);
    }
    // Undo / Redo.
    for (const bool redo : {false, true}) {
      if (!show_undo_) break;
      const ig::IRECT r = redo ? RedoRect() : UndoRect();
      const bool enabled = redo ? can_redo_ : can_undo_;
      DrawBox(g, r, enabled && hover_ == (redo ? kRedo : kUndo));
      g.DrawText(theme::Text(
                     theme::kSmall,
                     enabled ? theme::kText : theme::kTextDim.WithOpacity(0.5f),
                     ig::EAlign::Center),
                 redo ? "REDO" : "UNDO", r);
    }
  }

  bool IsDirty() override {
    // Redraw only when something shown changes.
    const PresetRef ref = model_.CurrentPreset();
    const bool modified = model_.PresetModified();
    const bool can_undo = model_.CanUndo(), can_redo = model_.CanRedo();
    const int slot = model_.CompareSlot();
    if (!(ref == shown_) || modified != modified_ || can_undo != can_undo_ ||
        can_redo != can_redo_ || slot != slot_) {
      shown_ = ref;
      slot_ = slot;
      modified_ = modified;
      can_undo_ = can_undo;
      can_redo_ = can_redo;
      SetDirty(false);
    }
    return IControl::IsDirty();
  }

  void OnMouseOver(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    const Part part = PartAt(x, y);
    if (part != hover_) {
      hover_ = part;
      SetTooltip(part == kAb     ? "A/B compare: switch to the other settings "
                                   "(each slot keeps its own preset and undo)."
                 : part == kCopy ? "Copy these settings over the other A/B "
                                   "slot (A to B, or B to A)."
                                 : kTooltip);
      SetDirty(false);
    }
  }

  void OnMouseOut() override {
    hover_ = kNone;
    SetDirty(false);
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    switch (PartAt(x, y)) {
      case kName:
        OpenMenu();
        break;
      case kUndo:
        model_.Undo();
        break;
      case kRedo:
        model_.Redo();
        break;
      case kAb:
        model_.SwitchCompare();
        break;
      case kCopy:
        model_.CopyCompare();
        break;
      case kNone:
        break;
    }
    SetDirty(false);
  }

  void OnPopupMenuSelection(iplug::igraphics::IPopupMenu* menu,
                            int val_idx) override {
    if (!menu) return;
    // `menu` is the (sub)menu holding the chosen item, tagged with its action.
    const iplug::igraphics::IPopupMenu::Item* chosen = menu->GetChosenItem();
    if (!chosen) return;
    const int action = chosen->GetTag();
    if (action >= 0) {
      Load(action);
    } else if (action == kSave) {
      Save(model_.CurrentPreset().name);
    } else if (action == kSaveAs) {
      const PresetRef ref = model_.CurrentPreset();
      PromptName(kSaveAs, ref.name.empty() ? "My Preset" : ref.name);
    } else if (action == kRename) {
      PromptName(kRename, model_.CurrentPreset().name);
    } else if (action == kShowFolder) {
      ShowFolder();
    }
    SetDirty(false);
  }

  void OnTextEntryCompletion(const char* str, int val_idx) override {
    const std::string name = CleanPresetName(str);
    if (name.empty()) return;
    if (entry_ == kRename) {
      std::string error;
      if (!model_.RenamePreset(name, &error)) ShowError(error);
    } else if (model_.Presets().Find({name, true}) >= 0 &&
               !(model_.CurrentPreset() == PresetRef{name, true})) {
      GetUI()->ShowMessageBox(
          ("Replace the user preset \"" + name + "\"?").c_str(),
          "Everything EQ", iplug::igraphics::kMB_YESNO,
          [this, name](iplug::igraphics::EMsgBoxResult result) {
            if (result == iplug::igraphics::kYES) Save(name);
          });
    } else {
      Save(name);
    }
    SetDirty(false);
  }

 private:
  bool show_undo_ = true;
  enum Part { kNone, kName, kAb, kCopy, kUndo, kRedo };
  static constexpr const char* kTooltip =
      "Presets: factory presets and your own (saved as files, so they work "
      "in any host). * means the settings have changed since the preset was "
      "loaded or saved.";
  // Menu actions other than loading preset i (>= 0).
  static constexpr int kNoAction = -1;
  static constexpr int kSave = -2;
  static constexpr int kSaveAs = -3;
  static constexpr int kRename = -4;
  static constexpr int kShowFolder = -5;

  static constexpr float kButtonWidth = 38.f;
  static constexpr float kGap = 3.f;

  iplug::igraphics::IRECT RedoRect() const {
    if (!show_undo_)
      return iplug::igraphics::IRECT(mRECT.R, mRECT.T, mRECT.R, mRECT.B);
    return mRECT.GetFromRight(kButtonWidth);
  }
  iplug::igraphics::IRECT UndoRect() const {
    if (!show_undo_) return RedoRect();
    return RedoRect().GetTranslated(-(kButtonWidth + kGap), 0.f);
  }
  iplug::igraphics::IRECT CopyRect() const {
    if (!show_undo_) return UndoRect();
    return UndoRect().GetTranslated(-(kButtonWidth + 3.f * kGap), 0.f);
  }
  iplug::igraphics::IRECT AbRect() const {
    if (!show_undo_) return UndoRect();
    return CopyRect().GetTranslated(-(kButtonWidth + kGap), 0.f);
  }
  iplug::igraphics::IRECT NameRect() const {
    if (!show_undo_) return mRECT;
    return iplug::igraphics::IRECT(mRECT.L, mRECT.T, AbRect().L - 2.f * kGap,
                                   mRECT.B);
  }

  Part PartAt(float x, float y) const {
    if (NameRect().Contains(x, y)) return kName;
    if (show_undo_ && AbRect().Contains(x, y)) return kAb;
    if (show_undo_ && CopyRect().Contains(x, y)) return kCopy;
    if (UndoRect().Contains(x, y)) return kUndo;
    if (RedoRect().Contains(x, y)) return kRedo;
    return kNone;
  }

  static void DrawBox(iplug::igraphics::IGraphics& g,
                      const iplug::igraphics::IRECT& r, bool hover) {
    g.FillRoundRect(hover ? theme::kPanelRaised : theme::kPanel, r, 3.f);
    g.DrawRoundRect(theme::kBorder, r, 3.f);
  }

  void Load(int index) {
    std::string error;
    if (!model_.LoadPreset(index, &error)) ShowError(error);
  }

  void Save(const std::string& name) {
    std::string error;
    if (!model_.SavePreset(name, &error)) ShowError(error);
  }

  void OpenMenu() {
    namespace ig = iplug::igraphics;
    model_.RefreshPresets();
    const PresetLibrary& lib = model_.Presets();
    const PresetRef current = model_.CurrentPreset();
    const bool is_user = current.user && lib.Find(current) >= 0;
    menu_.Clear();
    using Item = ig::IPopupMenu::Item;
    auto add = [](ig::IPopupMenu& menu, const std::string& text, int action,
                  int flags) {
      menu.AddItem(new Item(text.c_str(), flags, action));
    };
    auto preset_flags = [&](int i) {
      return lib.Ref(i) == current ? Item::kChecked : Item::kNoFlags;
    };
    // Entries [begin, end) in order, those with a category in a submenu per
    // category (placed where its first preset is).
    auto add_presets = [&](int begin, int end) {
      std::vector<std::string> folders;
      for (int i = begin; i < end; ++i) {
        const std::string& folder = lib.entries()[i].category;
        if (folder.empty()) {
          add(menu_, lib.entries()[i].name, i, preset_flags(i));
          continue;
        }
        if (std::find(folders.begin(), folders.end(), folder) !=
            folders.end()) {
          continue;
        }
        folders.push_back(folder);
        auto* sub = new ig::IPopupMenu();
        bool has_current = false;
        for (int k = i; k < end; ++k) {
          if (lib.entries()[k].category != folder) continue;
          add(*sub, lib.entries()[k].name, k, preset_flags(k));
          has_current |= lib.Ref(k) == current;
        }
        // The folder holding the current preset is checked too.
        menu_.AddItem(folder.c_str(), sub)->SetChecked(has_current);
      }
    };
    add(menu_, "Factory", kNoAction, Item::kTitle);
    add_presets(0, lib.num_factory());
    menu_.AddSeparator();
    add(menu_, "User", kNoAction, Item::kTitle);
    const int n = static_cast<int>(lib.entries().size());
    if (n == lib.num_factory()) {
      add(menu_, "(none yet: use Save As)", kNoAction, Item::kDisabled);
    }
    add_presets(lib.num_factory(), n);
    menu_.AddSeparator();
    const int user_flags = is_user ? Item::kNoFlags : Item::kDisabled;
    add(menu_, is_user ? "Save \"" + current.name + "\"" : "Save", kSave,
        user_flags);
    add(menu_, "Save As...", kSaveAs, Item::kNoFlags);
    add(menu_, "Rename...", kRename, user_flags);
    add(menu_, "Show Presets Folder", kShowFolder, Item::kNoFlags);
    GetUI()->CreatePopupMenu(*this, menu_, NameRect());
  }

  void PromptName(int mode, const std::string& initial) {
    entry_ = mode;
    GetUI()->CreateTextEntry(*this, theme::Text(theme::kValue), NameRect(),
                             initial.c_str());
  }

  void ShowFolder() {
    const std::filesystem::path& dir = model_.Presets().user_dir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    WDL_String path(dir.string().c_str());
    GetUI()->RevealPathInExplorerOrFinder(path, false);
  }

  void ShowError(const std::string& error) {
    GetUI()->ShowMessageBox(error.c_str(), "Everything EQ",
                            iplug::igraphics::kMB_OK);
  }

  EditorModel& model_;
  iplug::igraphics::IPopupMenu menu_;
  int entry_ = kSaveAs;       // What the text entry is for.
  Part hover_ = kNone;
  PresetRef shown_;
  int slot_ = 0;
  bool modified_ = false;
  bool can_undo_ = false;
  bool can_redo_ = false;
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_PLUGIN_UI_PRESET_BAR_H_
