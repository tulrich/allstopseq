#include "plugin/all_stops_eq.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#if defined(OS_MAC)
#include <CoreFoundation/CoreFoundation.h>
#endif

#include "IPlugPaths.h"
#include "IPlug_include_in_plug_src.h"
#include "dsp/common/denormals.h"
#include "dsp/common/math.h"
#include "model/presets.h"
#include "model/state.h"
#include "plugin/ui/editor.h"
#include "plugin/ui/widgets.h"

namespace eeq {

namespace ig = iplug::igraphics;

namespace {

// ~/Library/Application Support/All Stops EQ/Presets (macOS),
// %LOCALAPPDATA%\All Stops EQ\Presets (Windows).
std::filesystem::path UserPresetDir() {
  WDL_String path;
  iplug::AppSupportPath(path);
  return std::filesystem::path(path.Get()) / "All Stops EQ" / "Presets";
}

}  // namespace

bool AllStopsEq::LogicFamilyHost() const {
#if defined(AU_API)
  return GetHost() == iplug::kHostLogic || GetHost() == iplug::kHostGarageBand;
#elif defined(AUv3_API) && defined(OS_MAC)
  // An AUv3 host can't be asked its name.  Logic, GarageBand and MainStage
  // run AUv3 in the extension's own process (other Mac DAWs load the AUv2),
  // so that counts as theirs; a host that loads it in-process is the main
  // bundle.
  static const bool logic = [] {
    CFBundleRef bundle = CFBundleGetMainBundle();
    CFStringRef id = bundle ? CFBundleGetIdentifier(bundle) : nullptr;
    char text[256] = "";
    if (!id || !CFStringGetCString(id, text, sizeof(text),
                                   kCFStringEncodingUTF8)) {
      return true;
    }
    const std::string s(text);
    return s.find("AllStopsEQ") != std::string::npos ||
           s.rfind("com.apple.logic", 0) == 0 ||
           s.rfind("com.apple.garageband", 0) == 0 ||
           s.rfind("com.apple.mainstage", 0) == 0;
  }();
  return logic;
#else
  return false;
#endif
}

AllStopsEq::AllStopsEq(const iplug::InstanceInfo& info)
    : iplug::Plugin(
          info, iplug::MakeConfig(kNumParams,
                                  static_cast<int>(FactoryPresets().size()))),
      presets_(UserPresetDir()) {
  for (auto& levels : group_spectra_) {
    for (std::atomic<float>& l : levels) l = SpectralEnvelope::kFloorDb;
  }
  diag_ = std::make_unique<AudioDiagnostics>(UserPresetDir().parent_path() /
                                             "Logs" / "audio.log");
  InitParams();
  MakeFactoryPresets();
  // Host bypass (AU, VST3) crossfades in the engine instead of switching
  // abruptly to iPlug2's pass-through.
  SetProcessWhileBypassed(true);

#if IPLUG_DSP
  SetChannelLabel(iplug::ERoute::kInput, 0, "Main L");
  SetChannelLabel(iplug::ERoute::kInput, 1, "Main R");
  SetChannelLabel(iplug::ERoute::kInput, 2, "Sidechain L");
  SetChannelLabel(iplug::ERoute::kInput, 3, "Sidechain R");
#endif

#if IPLUG_EDITOR
#if defined(APP_API)
  // For screenshots: EEQ_EDITOR_SIZE=WxH, EEQ_PRESET=<preset index>,
  // EEQ_BAND=<selected band, from 1>.
  if (const char* preset = std::getenv("EEQ_PRESET")) {
    LoadPreset(std::atoi(preset), nullptr);
  }
  if (const char* band = std::getenv("EEQ_BAND")) {
    selected_band_ = std::clamp(std::atoi(band) - 1, 0, kNumBands - 1);
  }
  if (const char* size = std::getenv("EEQ_EDITOR_SIZE")) {
    int w = 0, h = 0;
    if (std::sscanf(size, "%dx%d", &w, &h) == 2) {
      editor_width_ = std::clamp(w, PLUG_MIN_WIDTH, PLUG_MAX_WIDTH);
      editor_height_ = std::clamp(h, PLUG_MIN_HEIGHT, PLUG_MAX_HEIGHT);
    }
  }
#endif
  mMakeGraphicsFunc = [&]() {
    // Reopen at the size the window had last.
    return ig::MakeGraphics(*this, editor_width_, editor_height_, PLUG_FPS,
                            GetScaleForScreen(editor_width_, editor_height_));
  };

  mLayoutFunc = [&](ig::IGraphics* graphics) {
    if (editor_) {  // A resize: lay the existing controls out again.
      editor_width_ = graphics->Width();
      editor_height_ = graphics->Height();
      editor_->Layout();
      return;
    }
#if defined(AUv3_API)
    // AUv3 hosts ignore size requests from the plug-in, so there's no grip:
    // the host resizes the window (e.g. by its edges in Logic).
    graphics->SetLayoutOnResize(true);
#else
    graphics->AttachCornerResizer(new GripResizer(graphics->GetBounds(), 18.f),
                                  ig::EUIResizerMode::Size, true);
#endif
    graphics->LoadFont("Roboto-Regular", ROBOTO_FN);
    // Command-Z / Shift-Command-Z (Control on Windows), when the host passes
    // the keys on.
    graphics->SetKeyHandlerFunc(
        [this](const iplug::IKeyPress& key, bool is_up) {
          const char c = static_cast<char>(std::tolower(key.utf8[0]));
          if (!key.C || key.A) return false;
          if (key.VK == 'Z' || c == 'z') {
            if (!is_up) key.S ? Redo() : Undo();
            return true;
          }
          // Command-C / Command-V: copy the edited band, paste onto the
          // selected bands.
          if (editor_ && (key.VK == 'C' || c == 'c')) {
            return is_up || editor_->CopySelectedBand();
          }
          if (editor_ && (key.VK == 'V' || c == 'v')) {
            return is_up || editor_->PasteToSelection();
          }
          return false;
        });
    editor_ = std::make_unique<Editor>(*graphics, *this);
    editor_open_ = true;
    diag_->Event("editor opened");
    layout_changed_ = true;
  };
#endif
}

AllStopsEq::~AllStopsEq() {
#if defined(APP_API)
  test_stop_ = true;
  if (test_thread_.joinable()) test_thread_.join();
#endif
}

LiveBands AllStopsEq::LiveBandState() const {
  LiveBands s{};
  for (int b = 0; b < kNumBands; ++b) {
    for (int slot = 0; slot < 2; ++slot) {
      s[b].control[slot] =
          band_controls_[b][slot].load(std::memory_order_relaxed);
    }
    for (int i = 0; i < kVocoderBands; ++i) {
      s[b].shape[i] = vocoder_shapes_[b][i].load(std::memory_order_relaxed);
    }
  }
  return s;
}

std::array<SpectralLevels, kNumGroups> AllStopsEq::LiveSpectra() const {
  std::array<SpectralLevels, kNumGroups> s{};
  for (int g = 0; g < kNumGroups; ++g) {
    for (int i = 0; i < kSpectralBands; ++i) {
      s[g][i] = group_spectra_[g][i].load(std::memory_order_relaxed);
    }
  }
  return s;
}

GroupControls AllStopsEq::LiveControls() const {
  GroupControls c{};
  for (int g = 0; g < kNumGroups; ++g) {
    c[g] = group_controls_[g].load(std::memory_order_relaxed);
  }
  return c;
}

std::array<EditorModel::Tracked, kNumGroups> AllStopsEq::LiveTracking()
    const {
  std::array<Tracked, kNumGroups> t{};
  for (int g = 0; g < kNumGroups; ++g) {
    t[g] = {group_tracked_[g].load(std::memory_order_relaxed),
            group_voiced_[g].load(std::memory_order_relaxed)};
  }
  return t;
}

int AllStopsEq::PopAnalyzerSamples(AnalyzerSource source, float* dest,
                                     int max_count) {
  auto& ring = source == AnalyzerSource::kPost        ? analyzer_post_
               : source == AnalyzerSource::kSidechain ? analyzer_sc_
                                                      : analyzer_pre_;
  return static_cast<int>(ring.Pop(dest, static_cast<size_t>(max_count)));
}

int AllStopsEq::PopDetectorFrames(DetectorFrame* dest, int max_count) {
  return static_cast<int>(
      detector_frames_.Pop(dest, static_cast<size_t>(max_count)));
}

void AllStopsEq::SelectBand(int band) {
  selected_band_ = std::clamp(band, 0, kNumBands - 1);
#if IPLUG_EDITOR
  if (editor_) editor_->OnBandSelected(selected_band_);
#endif
}

void AllStopsEq::BeginEdit(int param_id) {
  BeginInformHostOfParamChangeFromUI(param_id);
}

void AllStopsEq::SetEdit(int param_id, double normalized) {
  SendParameterValueFromUI(param_id, normalized);
  // Keep any controls bound to this parameter in sync.
  SendParameterValueFromDelegate(param_id, GetParam(param_id)->GetNormalized(),
                                 true);
}

void AllStopsEq::EndEdit(int param_id) {
  EndInformHostOfParamChangeFromUI(param_id);
}

void AllStopsEq::BeginInformHostOfParamChangeFromUI(int param_index) {
  if (!applying_undo_) undo_.BeginGesture();
  iplug::Plugin::BeginInformHostOfParamChangeFromUI(param_index);
}

void AllStopsEq::SendParameterValueFromUI(int param_index,
                                            double normalized) {
  const iplug::IParam* p = GetParam(param_index);
  const double before = p->Value();
  if (!exact_values_) {
    // UI edits land on the parameter's detents (controls keep their own
    // unsnapped position while dragging).
    normalized = p->ToNormalized(SnapParamValue(CurrentValues(), param_index,
                                                p->FromNormalized(normalized)));
  }
  iplug::Plugin::SendParameterValueFromUI(param_index, normalized);
  if (!applying_undo_) {
    undo_.Record(param_index, before, GetParam(param_index)->Value());
  }
}

void AllStopsEq::EndInformHostOfParamChangeFromUI(int param_index) {
  iplug::Plugin::EndInformHostOfParamChangeFromUI(param_index);
  if (!applying_undo_) undo_.EndGesture();
}

void AllStopsEq::ApplyValues(const ParamValues& values) {
  undo_.EndAllGestures();
  undo_.BeginGesture();
  exact_values_ = true;
  for (int id = 0; id < kNumParams; ++id) {
    const iplug::IParam* p = GetParam(id);
    if (p->Value() == values[id]) continue;
    BeginEdit(id);
    SetEdit(id, p->ToNormalized(values[id]));
    EndEdit(id);
  }
  exact_values_ = false;
  undo_.EndGesture();
}

void AllStopsEq::ApplyChanges(const std::vector<ParamChange>& changes) {
  applying_undo_ = true;
  exact_values_ = true;
  for (const ParamChange& c : changes) {
    BeginEdit(c.id);
    SetEdit(c.id, GetParam(c.id)->ToNormalized(c.value));
    EndEdit(c.id);
  }
  exact_values_ = false;
  applying_undo_ = false;
}

void AllStopsEq::Undo() {
  SyncUiState();
  undo_.EndAllGestures();
  ApplyChanges(undo_.Undo());
}

void AllStopsEq::Redo() {
  SyncUiState();
  undo_.EndAllGestures();
  ApplyChanges(undo_.Redo());
}

void AllStopsEq::SyncUiState() {
  if (state_restored_.exchange(false)) {
    // The host replaced the settings (project load, its preset menu): the
    // history no longer applies.
    undo_.Clear();
    other_undo_.Clear();
    preset_values_.reset();
  }
}

int AllStopsEq::CompareSlot() const {
  std::lock_guard<std::mutex> lock(preset_mutex_);
  return compare_.active;
}

void AllStopsEq::SwitchCompare() {
  SyncUiState();
  undo_.EndAllGestures();
  const ParamValues current = CurrentValues();
  ParamValues next = current;  // A slot not used yet starts as a copy.
  {
    std::lock_guard<std::mutex> lock(preset_mutex_);
    PresetRef next_preset = current_preset_;
    MatchCurves next_match = match_;
    if (compare_.other) {
      next = *compare_.other;
      next_preset = compare_.other_preset;
      next_match = compare_.other_match;
    }
    compare_.other = current;
    compare_.other_preset = current_preset_;
    compare_.other_match = match_;
    match_ = next_match;
    ++match_epoch_;
    ++param_epoch_;
    compare_.active ^= 1;
    current_preset_ = next_preset;
  }
  std::swap(undo_, other_undo_);
  std::vector<ParamChange> changes;
  for (int id = 0; id < kNumParams; ++id) {
    if (next[id] != current[id]) changes.push_back({id, next[id]});
  }
  ApplyChanges(changes);
  preset_values_.reset();
}

void AllStopsEq::CopyCompare() {
  SyncUiState();
  const ParamValues current = CurrentValues();
  std::lock_guard<std::mutex> lock(preset_mutex_);
  compare_.other = current;
  compare_.other_preset = current_preset_;
  compare_.other_match = match_;
  other_undo_.Clear();
}

MatchCurves AllStopsEq::Match() const {
  std::lock_guard<std::mutex> lock(preset_mutex_);
  return match_;
}

void AllStopsEq::SetMatch(int band, const MatchCurve& curve) {
  if (band < 0 || band >= kNumBands) return;
  {
    std::lock_guard<std::mutex> lock(preset_mutex_);
    match_[band] = curve;
    ++match_epoch_;
  }
  ++param_epoch_;  // For PresetModified().
}

void AllStopsEq::RefreshPresets() {
  presets_.Refresh();
  preset_values_.reset();  // A user preset may have changed on disk.
}

PresetRef AllStopsEq::CurrentPreset() const {
  std::lock_guard<std::mutex> lock(preset_mutex_);
  return current_preset_;
}

void AllStopsEq::SetCurrentPreset(const PresetRef& ref) {
  std::lock_guard<std::mutex> lock(preset_mutex_);
  current_preset_ = ref;
}

bool AllStopsEq::PresetModified() {
  SyncUiState();
  const PresetRef ref = CurrentPreset();
  if (ref.name.empty()) return false;
  if (!preset_values_ || !(preset_values_ref_ == ref)) {
    preset_values_ = presets_.Load(presets_.Find(ref), nullptr, &preset_match_);
    preset_values_ref_ = ref;
    modified_epoch_ = ~0u;
  }
  if (!preset_values_) return false;  // E.g. a deleted user preset.
  const unsigned epoch = param_epoch_.load(std::memory_order_relaxed);
  if (epoch != modified_epoch_) {
    modified_epoch_ = epoch;
    modified_ = !ValuesMatch(CurrentValues(), *preset_values_) ||
                !(Match() == preset_match_);
  }
  return modified_;
}

bool AllStopsEq::LoadPreset(int index, std::string* error) {
  SyncUiState();
  MatchCurves match{};
  const std::optional<ParamValues> values = presets_.Load(index, error, &match);
  if (!values) return false;
  ApplyValues(*values);
  {
    std::lock_guard<std::mutex> lock(preset_mutex_);
    match_ = match;
    ++match_epoch_;
  }
  preset_match_ = match;
  SetCurrentPreset(presets_.Ref(index));
  preset_values_ = values;
  preset_values_ref_ = presets_.Ref(index);
  modified_epoch_ = ~0u;
  return true;
}

bool AllStopsEq::SavePreset(std::string_view name, std::string* error) {
  SyncUiState();
  const MatchCurves match = Match();
  const int index = presets_.Save(name, CurrentValues(), error, &match);
  if (index < 0) return false;
  SetCurrentPreset(presets_.Ref(index));
  preset_values_.reset();
  return true;
}

bool AllStopsEq::RenamePreset(std::string_view name, std::string* error) {
  SyncUiState();
  const int index = presets_.Find(CurrentPreset());
  if (index < presets_.num_factory()) {
    if (error) *error = "Only user presets can be renamed.";
    return false;
  }
  const int renamed = presets_.Rename(index, name, error);
  if (renamed < 0) return false;
  SetCurrentPreset(presets_.Ref(renamed));
  preset_values_.reset();
  return true;
}

void AllStopsEq::InitParams() {
  const std::vector<ParamSpec>& table = ParamTable();
  for (int id = 0; id < kNumParams; ++id) {
    const ParamSpec& s = table[id];
    iplug::IParam* param = GetParam(id);
    const int flags = s.automatable ? 0 : iplug::IParam::kFlagCannotAutomate;
    switch (s.kind) {
      case ParamKind::kEnum:
        param->InitEnum(s.name.c_str(), static_cast<int>(s.default_value),
                        static_cast<int>(s.enum_labels.size()), "", flags,
                        s.group.c_str());
        for (size_t i = 0; i < s.enum_labels.size(); ++i) {
          param->SetDisplayText(static_cast<double>(i),
                                s.enum_labels[i].c_str());
        }
        break;
      case ParamKind::kBool:
        param->InitBool(s.name.c_str(), s.default_value >= 0.5, "", flags,
                        s.group.c_str(), "Off", "On");
        break;
      case ParamKind::kContinuous:
        if (s.unit == kRatioUnit) {
          // "4.0:1", and the infinity sign at the top; or the Span it gives
          // ("20.0 dB") for a group whose bands sweep (D22).
          param->InitDouble(
              s.name.c_str(), s.default_value, s.min, s.max, s.step, "",
              flags, s.group.c_str(), iplug::IParam::ShapeExp(),
              iplug::IParam::kUnitCustom,
              [this, id](double value, WDL_String& text) {
                text.Set(FormatParamValue(CurrentValues(), id, value).c_str());
              });
          param->SetParseFunc([this, id](const char* text, double& value) {
            const std::optional<double> v =
                ParseSlotText(CurrentValues(), id, text);
            if (v) value = *v;
            return v.has_value();
          });
        } else if (s.log) {
          param->InitDouble(s.name.c_str(), s.default_value, s.min, s.max,
                            s.step > 0.0 ? s.step : 0.001, s.unit.c_str(),
                            flags, s.group.c_str(), iplug::IParam::ShapeExp());
        } else {
          param->InitDouble(s.name.c_str(), s.default_value, s.min, s.max,
                            s.step > 0.0 ? s.step : 0.001, s.unit.c_str(),
                            flags, s.group.c_str());
        }
        break;
      case ParamKind::kOption:
        // An integer whose display text follows the band type, so hosts show
        // e.g. "24 dB/oct" for LP and "Flat" for Vowel.
        param->InitInt(s.name.c_str(), static_cast<int>(s.default_value),
                       static_cast<int>(s.min), static_cast<int>(s.max), "",
                       flags, s.group.c_str());
        param->SetDisplayFunc([this, id](double value, WDL_String& text) {
          text.Set(FormatParamValue(CurrentValues(), id, value).c_str());
        });
        param->SetParseFunc([this, id](const char* text, double& value) {
          const std::optional<double> v =
              ParseSlotText(CurrentValues(), id, text);
          if (v) value = *v;
          return v.has_value();
        });
        break;
      case ParamKind::kSlot:
        // Normalized; the display text follows the band type (D14).
        param->InitDouble(
            s.name.c_str(), s.default_value, 0.0, 1.0, 1e-6, "", flags,
            s.group.c_str(), iplug::IParam::ShapeLinear(),
            iplug::IParam::kUnitCustom,
            [this, id](double value, WDL_String& text) {
              text.Set(FormatParamValue(CurrentValues(), id, value).c_str());
            });
        param->SetParseFunc([this, id](const char* text, double& value) {
          const std::optional<double> v =
              ParseSlotText(CurrentValues(), id, text);
          if (v) value = *v;
          return v.has_value();
        });
        break;
    }
  }
}

void AllStopsEq::MakeFactoryPresets() {
  for (const Preset& preset : FactoryPresets()) {
    iplug::IByteChunk chunk;
    chunk.PutStr(eeq::SerializeState(ValuesFromEngineParams(preset.params),
                                     {preset.name, false}, {},
                                     &preset.params.match)
                     .c_str());
    MakePresetFromChunk(preset.name.c_str(), chunk);
  }
}

ParamValues AllStopsEq::CurrentValues() const {
  ParamValues values{};
  for (int id = 0; id < kNumParams; ++id) values[id] = GetParam(id)->Value();
  return values;
}

void AllStopsEq::OnParamChange(int param_index) {
  params_dirty_ = true;
  param_epoch_.fetch_add(1, std::memory_order_relaxed);
  if (param_index == GlobalParamId(GlobalField::kLookahead)) UpdateLatency();
}

void AllStopsEq::UpdateLatency() {
  // Must match Engine::ApplyStaticDesigns().
  const double ms = GetParam(GlobalParamId(GlobalField::kLookahead))->Value();
  const int samples = static_cast<int>(std::lround(
      std::clamp(ms, 0.0, kMaxLookaheadMs) * GetSampleRate() / 1000.0));
  if (samples != GetLatency()) SetLatency(samples);
  diag_->NoteLatency(samples);
}

bool AllStopsEq::SerializeState(iplug::IByteChunk& chunk) const {
  const ParamValues values = CurrentValues();
  std::lock_guard<std::mutex> lock(preset_mutex_);
  chunk.PutStr(
      eeq::SerializeState(values, current_preset_, compare_, &match_).c_str());
  return true;
}

int AllStopsEq::UnserializeState(const iplug::IByteChunk& chunk,
                                   int start_pos) {
  WDL_String text;
  const int end_pos = chunk.GetStr(text, start_pos);
  if (end_pos < 0) return -1;
  diag_->Event("state restored (" + std::to_string(text.GetLength()) +
               " bytes)");
  PresetRef preset;
  std::optional<AbState> compare;
  MatchCurves match{};
  const std::optional<ParamValues> values =
      DeserializeState(text.Get(), &preset, &compare, &match);
  if (!values) return -1;
  {
    std::lock_guard<std::mutex> lock(preset_mutex_);
    current_preset_ = preset;
    match_ = match;
    ++match_epoch_;
    ++param_epoch_;
    // A state without a comparison (e.g. a preset) loads into the active
    // slot and leaves the other one alone.
    if (compare) compare_ = *compare;
  }
  state_restored_ = true;
  ENTER_PARAMS_MUTEX
  for (int id = 0; id < kNumParams; ++id) GetParam(id)->Set((*values)[id]);
  OnParamReset(iplug::kPresetRecall);
  LEAVE_PARAMS_MUTEX
  return end_pos;
}

void AllStopsEq::StartGainMatch() {
  match_progress_ = 0.f;  // Until the audio thread takes it up.
  match_command_ = 1;
}

void AllStopsEq::CancelGainMatch() {
  match_progress_ = -1.f;
  match_command_ = 2;
}

void AllStopsEq::ApplyGainMatch() {
  if (!match_done_.exchange(false)) return;
  const int id = GlobalParamId(GlobalField::kOutputGain);
  const iplug::IParam* p = GetParam(id);
  const double before = p->Value();
  const double wanted = before + match_db_.load(std::memory_order_relaxed);
  const double after = std::clamp(wanted, p->GetMin(), p->GetMax());
  exact_values_ = true;  // No 0.5 dB detent.
  SetValueGesture(id, p->ToNormalized(after));
  exact_values_ = false;
  last_match_ = {last_match_.count + 1, static_cast<float>(after - before),
                 after != wanted};
}

void AllStopsEq::OnIdle() {
#if defined(APP_API)
  // EEQ_TEST_SIGNAL: for profiling the editor without an audio device, a
  // thread plays the test signal through ProcessBlock in real time.
  if (test_signal_ && scratch_[0].empty()) OnReset();  // No audio device.
  if (test_signal_ && !test_thread_.joinable() && !scratch_[0].empty()) {
    const int n = static_cast<int>(scratch_[0].size());
    const double fs = GetSampleRate();
    test_thread_ = std::thread([this, n, fs] {
      std::vector<iplug::sample> buffers(6 * n);
      iplug::sample* in[4] = {&buffers[0], &buffers[n], &buffers[2 * n],
                              &buffers[3 * n]};
      iplug::sample* out[2] = {&buffers[4 * n], &buffers[5 * n]};
      auto next = std::chrono::steady_clock::now();
      const auto period = std::chrono::duration<double>(n / fs);
      while (!test_stop_) {
        ProcessBlock(in, out, n);
        next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            period);
        std::this_thread::sleep_until(next);
      }
    });
  }
#endif
#if IPLUG_EDITOR
  SyncUiState();
  ApplyGainMatch();
  if (!editor_) return;
  EditorIdleData data;
  for (int i = 0; i < kNumMeterChannels; ++i) {
    data.peaks[i] = peaks_[i].exchange(0.f, std::memory_order_relaxed);
  }
  data.transport_started = transport_started_.exchange(false);
  for (int i = 0; i < kMaxIn; ++i) data.in_connected[i] = in_connected_[i];
  for (int i = 0; i < kMaxOut; ++i) data.out_connected[i] = out_connected_[i];
  data.layout_changed = layout_changed_.exchange(false);
  data.latency_samples = GetLatency();
  editor_->Idle(data);
#endif
}

void AllStopsEq::OnUIClose() {
#if IPLUG_EDITOR
  editor_open_ = false;
  diag_->Event("editor closed");
  undo_.EndAllGestures();
  editor_.reset();  // Its controls are owned and deleted by IGraphics.
#endif
}

#if IPLUG_DSP
void AllStopsEq::OnReset() {
  const int max_block = std::max(GetBlockSize(), 1);
  diag_->Event("reset: " + std::to_string(GetSampleRate()) + " Hz, block " +
               std::to_string(GetBlockSize()) + ", host " +
               std::to_string(static_cast<int>(GetHost())) +
               (LogicFamilyHost() ? " (Logic family)" : "") + ", api " +
               std::to_string(static_cast<int>(GetAPI())));
  for (auto& buffer : scratch_) buffer.assign(max_block, 0.f);
  engine_->Prepare(GetSampleRate());
  gain_match_.Prepare(GetSampleRate());
  engine_->FadeInFromDry();  // The filters restart from silence.
  params_dirty_ = true;
  UpdateLatency();
  // Logic and GarageBand only re-read AU latency when the transport starts.
  lookahead_gate_.set_host_defers_latency(LogicFamilyHost());
  lookahead_gate_.Reset(
      GetParam(GlobalParamId(GlobalField::kLookahead))->Value());
  layout_changed_ = true;
}

void AllStopsEq::OnActivate(bool enable) {
  diag_->Event(enable ? "activated" : "deactivated");
  layout_changed_ = true;
}

void AllStopsEq::GetBusName(iplug::ERoute direction, int bus_index,
                              int num_buses, WDL_String& name) const {
  if (direction == iplug::ERoute::kInput) {
    name.Set(bus_index == 0 ? "Main Input" : "Sidechain");
  } else {
    name.Set("Output");
  }
}

void AllStopsEq::UpdateConnections() {
  for (int i = 0; i < kMaxIn; ++i) {
    bool connected = IsChannelConnected(iplug::ERoute::kInput, i);
#if defined(APP_API)
    if (test_signal_) connected = i < 2;  // The test signal's stereo input.
#endif
    if (connected != in_connected_[i]) {
      in_connected_[i] = connected;
      layout_changed_ = true;
    }
  }
  for (int i = 0; i < kMaxOut; ++i) {
    bool connected = IsChannelConnected(iplug::ERoute::kOutput, i);
#if defined(APP_API)
    if (test_signal_) connected = true;
#endif
    if (connected != out_connected_[i]) {
      out_connected_[i] = connected;
      layout_changed_ = true;
    }
  }
}

void AllStopsEq::AccumulatePeak(int meter_channel, const iplug::sample* data,
                                  int num_frames) {
  float peak = 0.f;
  for (int i = 0; i < num_frames; ++i) {
    peak = std::max(peak, static_cast<float>(std::fabs(data[i])));
  }
  std::atomic<float>& slot = peaks_[meter_channel];
  float prev = slot.load(std::memory_order_relaxed);
  while (peak > prev &&
         !slot.compare_exchange_weak(prev, peak, std::memory_order_relaxed)) {
  }
}

void AllStopsEq::ProcessBlock(iplug::sample** inputs, iplug::sample** outputs,
                                int num_frames) {
  ScopedNoDenormals no_denormals;  // Covers the metering as well as the engine.
  UpdateConnections();
#if defined(APP_API)
  // For profiling the editor while audio plays: EEQ_TEST_SIGNAL=1 replaces
  // the input with noise pulsing at 1.5 Hz.
  if (test_signal_) {
    const int n_in = 2;
    for (int i = 0; i < num_frames; ++i) {
      test_seed_ = test_seed_ * 1664525u + 1013904223u;
      test_lp_ += 0.2 * (test_seed_ / 4294967296.0 - 0.5 - test_lp_);
      const double env =
          0.5 + 0.5 * std::sin(2.0 * kPi * 1.5 * test_phase_++ /
                               GetSampleRate());
      for (int c = 0; c < n_in; ++c) inputs[c][i] = 0.8 * env * env * test_lp_;
    }
  }
#endif

  const bool running = GetTransportIsRunning();
  const bool started = running && !transport_was_running_;
  if (started) transport_started_ = true;
  transport_was_running_ = running;

  // Logic and GarageBand pass the main input on the sidechain bus when no
  // sidechain is selected; treat an identical sidechain as silence.
  bool sc_same_as_main[2] = {false, false};
#if defined OS_MAC
  if (LogicFamilyHost()) {
    for (int c = 0; c < 2; ++c) {
      sc_same_as_main[c] = in_connected_[c] && in_connected_[2 + c] &&
                           !std::memcmp(inputs[c], inputs[2 + c],
                                        num_frames * sizeof(iplug::sample));
    }
  }
#endif

  const int max_block = static_cast<int>(scratch_[0].size());
  if (num_frames > max_block && max_block > 0) {
    // Hosts should not exceed the prepared block size; if one does, process
    // in pieces rather than dropping out.
    std::array<iplug::sample*, 8> in_ptrs{}, out_ptrs{};
    const int n_in = std::min<int>(MaxNChannels(iplug::ERoute::kInput), 8);
    const int n_out = std::min<int>(MaxNChannels(iplug::ERoute::kOutput), 8);
    diag_->CountOversizedBlock();
    for (int offset = 0; offset < num_frames; offset += max_block) {
      for (int c = 0; c < n_in; ++c) in_ptrs[c] = inputs[c] + offset;
      for (int c = 0; c < n_out; ++c) out_ptrs[c] = outputs[c] + offset;
      ProcessBlock(in_ptrs.data(), out_ptrs.data(),
                   std::min(max_block, num_frames - offset));
    }
    return;
  }
  if (num_frames > max_block) {  // Not prepared yet.
    diag_->CountUnpreparedBlock();
    for (int c = 0; c < NOutChansConnected(); ++c) {
      std::fill(outputs[c], outputs[c] + num_frames, 0.);
    }
    return;
  }

  diag_->BeginBlock(num_frames, GetSampleRate());
  {
    int bits = 0;
    for (int i = 0; i < kMaxIn; ++i) bits |= in_connected_[i] ? 1 << i : 0;
    for (int i = 0; i < kMaxOut; ++i) bits |= out_connected_[i] ? 16 << i : 0;
    diag_->SetLayout(bits);
  }

  // Map the host layout onto the engine's stereo main + stereo sidechain.
  float* in[2] = {scratch_[0].data(), scratch_[1].data()};
  float* sc[2] = {scratch_[2].data(), scratch_[3].data()};
  float* out[2] = {scratch_[4].data(), scratch_[5].data()};
  const bool main_r = in_connected_[1];
  const bool sc_l = in_connected_[2] && !sc_same_as_main[0];
  const bool sc_r = in_connected_[3] && !sc_same_as_main[1];
  for (int i = 0; i < num_frames; ++i) {
    in[0][i] = static_cast<float>(inputs[0][i]);
    in[1][i] = static_cast<float>(main_r ? inputs[1][i] : inputs[0][i]);
    sc[0][i] = sc_l ? static_cast<float>(inputs[2][i]) : 0.f;
    sc[1][i] = sc_r ? static_cast<float>(inputs[3][i]) : sc[0][i];
  }

  if (in_connected_[0]) AccumulatePeak(0, inputs[0], num_frames);
  if (main_r) AccumulatePeak(1, inputs[1], num_frames);
  if (sc_l) AccumulatePeak(2, inputs[2], num_frames);
  if (sc_r) AccumulatePeak(3, inputs[3], num_frames);

  // Rebuild the engine parameters only when something changed.
  const bool mono_output = !out_connected_[1];
  if (mono_output != mono_output_) {
    mono_output_ = mono_output;
    params_dirty_ = true;
  }
  const double applied_lookahead = lookahead_gate_.applied_ms();
  const double lookahead = lookahead_gate_.Update(
      GetParam(GlobalParamId(GlobalField::kLookahead))->Value(), running,
      started);
  if (lookahead != applied_lookahead) params_dirty_ = true;
  if (GetBypassed() != host_bypassed_) {
    host_bypassed_ = GetBypassed();
    params_dirty_ = true;
  }
  // New Match curves: copied when the UI isn't holding them (else next
  // block).
  const unsigned match_epoch = match_epoch_.load(std::memory_order_acquire);
  if (match_epoch != audio_match_epoch_ && preset_mutex_.try_lock()) {
    audio_match_ = match_;
    audio_match_epoch_ = match_epoch;
    preset_mutex_.unlock();
    params_dirty_ = true;
  }
  const bool rebuild = params_dirty_.exchange(false);
  const auto rebuild_start = std::chrono::steady_clock::now();
  if (rebuild) {
    EngineParams params = BuildEngineParams(CurrentValues(), mono_output_);
    params.match = audio_match_;
    params.global.lookahead_ms = lookahead;
    params.global.bypass = params.global.bypass || host_bypassed_;
    engine_->SetParams(params);
    listening_ = params.global.bypass || params.global.delta;
    for (const BandParams& b : params.bands) listening_ |= b.solo;
    for (const GroupParams& g : params.groups) listening_ |= g.sc_listen;
  }

  const int64_t rebuild_ns =
      rebuild ? std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - rebuild_start)
                    .count()
              : 0;
  engine_->set_run_idle_groups(editor_open_.load(std::memory_order_relaxed));
  engine_->Process(in, (sc_l || sc_r) ? sc : nullptr, out, num_frames);
  switch (match_command_.exchange(0, std::memory_order_relaxed)) {
    case 1:
      gain_match_.Start();
      break;
    case 2:
      gain_match_.Cancel();
      break;
  }
  if (gain_match_.Process(in, out, num_frames, listening_)) {
    match_db_.store(static_cast<float>(gain_match_.correction_db()),
                    std::memory_order_relaxed);
    match_done_ = true;
  }
  match_progress_.store(
      gain_match_.running() ? static_cast<float>(gain_match_.progress()) : -1.f,
      std::memory_order_relaxed);

  // Metering for the UI.
  for (int b = 0; b < kNumBands; ++b) {
    for (int slot = 0; slot < 2; ++slot) {
      band_controls_[b][slot].store(
          static_cast<float>(engine_->band_control(b, slot)),
          std::memory_order_relaxed);
    }
    const VocoderShape& shape = engine_->vocoder_shape(b);
    for (int i = 0; i < kVocoderBands; ++i) {
      vocoder_shapes_[b][i].store(shape[i], std::memory_order_relaxed);
    }
  }
  for (int g = 0; g < kNumGroups; ++g) {
    const DynamicsGroup& group = engine_->group(g);
    if (!group.spectral()) continue;
    for (int i = 0; i < kSpectralBands; ++i) {
      group_spectra_[g][i].store(static_cast<float>(group.spectrum().BandDb(i)),
                                 std::memory_order_relaxed);
    }
  }
  DetectorFrame frame;
  frame.samples = num_frames;
  for (int g = 0; g < kNumGroups; ++g) {
    DynamicsGroup& group = engine_->mutable_group(g);
    const DynamicsGroup::Meter m = group.TakeMeter();
    // D as the bands following the group apply it (a Gain target's share
    // of its range), or the group's own D when none does.
    const double activity = engine_->TakeGroupActivity(g);
    group_controls_[g].store(
        static_cast<float>(activity >= 0.0
                               ? activity
                               : std::max(group.control(0), group.control(1))),
        std::memory_order_relaxed);
    frame.trigger_min[g] = static_cast<float>(m.trigger_min);
    frame.trigger_max[g] = static_cast<float>(m.trigger_max);
    frame.control_max[g] =
        static_cast<float>(activity >= 0.0 ? activity : m.control_max);
    group_tracked_[g].store(static_cast<float>(m.tracked),
                            std::memory_order_relaxed);
    group_voiced_[g].store(m.voiced, std::memory_order_relaxed);
  }
  if (editor_open_.load(std::memory_order_relaxed)) {
    detector_frames_.Push(frame);
    float* mono = scratch_[6].data();
    for (int i = 0; i < num_frames; ++i) mono[i] = 0.5f * (in[0][i] + in[1][i]);
    analyzer_pre_.Push(mono, num_frames);
    for (int i = 0; i < num_frames; ++i)
      mono[i] = 0.5f * (out[0][i] + out[1][i]);
    analyzer_post_.Push(mono, num_frames);
    if (sc_l || sc_r) {
      for (int i = 0; i < num_frames; ++i)
        mono[i] = 0.5f * (sc[0][i] + sc[1][i]);
      analyzer_sc_.Push(mono, num_frames);
    }
  }

  int num_out = NOutChansConnected();
#if defined(APP_API)
  if (test_signal_) num_out = 2;
#endif
  for (int c = 0; c < num_out; ++c) {
    for (int i = 0; i < num_frames; ++i) outputs[c][i] = out[c][i];
    AccumulatePeak(4 + c, outputs[c], num_frames);
  }
  diag_->NoteSidechain(sc, num_frames);
  diag_->EndBlock(in, out, num_frames, rebuild, rebuild_ns);
}
#endif  // IPLUG_DSP

}  // namespace eeq
