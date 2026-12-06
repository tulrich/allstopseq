#ifndef EVERYTHINGEQ_PLUGIN_EVERYTHING_EQ_H_
#define EVERYTHINGEQ_PLUGIN_EVERYTHING_EQ_H_

#include <array>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <thread>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "IControls.h"
#include "IPlug_include_in_plug_hdr.h"
#include "dsp/common/spsc_ring.h"
#include "dsp/engine/engine.h"
#include "dsp/engine/gain_match.h"
#include "plugin/audio_diagnostics.h"
#include "model/lookahead_gate.h"
#include "model/param_table.h"
#include "model/preset_library.h"
#include "model/state.h"
#include "model/undo_history.h"
#include "plugin/ui/editor_model.h"

namespace eeq {

class Editor;

// The Everything EQ plugin: host parameters, state and presets from model/,
// audio through eeq::Engine, UI from plugin/ui/ (Editor).
//
// Overrides keep iPlug2's method names.
class EverythingEq final : public iplug::Plugin, public EditorModel {
 public:
  explicit EverythingEq(const iplug::InstanceInfo& info);
  ~EverythingEq() override;

  void SetValuesGesture(const ParamValues& values) override {
    ApplyValues(values);
  }

  // EditorModel.
  ParamValues Values() const override { return CurrentValues(); }
  double SampleRate() const override { return GetSampleRate(); }
  GroupControls LiveControls() const override;
  LiveBands LiveBandState() const override;
  std::array<SpectralLevels, kNumGroups> LiveSpectra() const override;
  std::array<Tracked, kNumGroups> LiveTracking() const override;
  int PopAnalyzerSamples(AnalyzerSource source, float* dest,
                         int max_count) override;
  int PopDetectorFrames(DetectorFrame* dest, int max_count) override;
  int SelectedBand() const override { return selected_band_; }
  void SelectBand(int band) override;
  void BeginEdit(int param_id) override;
  void SetEdit(int param_id, double normalized) override;
  void EndEdit(int param_id) override;
  const PresetLibrary& Presets() const override { return presets_; }
  void RefreshPresets() override;
  PresetRef CurrentPreset() const override;
  bool PresetModified() override;
  bool LoadPreset(int index, std::string* error) override;
  bool SavePreset(std::string_view name, std::string* error) override;
  bool RenamePreset(std::string_view name, std::string* error) override;
  bool CanUndo() const override { return undo_.CanUndo(); }
  bool CanRedo() const override { return undo_.CanRedo(); }
  void Undo() override;
  void Redo() override;
  int CompareSlot() const override;
  void SwitchCompare() override;
  void CopyCompare() override;
  void StartGainMatch() override;
  void CancelGainMatch() override;
  float GainMatchProgress() const override { return match_progress_; }
  GainMatchResult LastGainMatch() const override { return last_match_; }
  MatchCurves Match() const override;
  void SetMatch(int band, const MatchCurve& curve) override;

  // Edits from the UI (controls and EditorModel) are recorded for undo.
  void BeginInformHostOfParamChangeFromUI(int param_index) override;
  void SendParameterValueFromUI(int param_index, double normalized) override;
  void EndInformHostOfParamChangeFromUI(int param_index) override;

  void OnIdle() override;
  void OnUIClose() override;
  void OnParamChange(int param_index) override;
  bool SerializeState(iplug::IByteChunk& chunk) const override;
  int UnserializeState(const iplug::IByteChunk& chunk, int start_pos) override;
#if IPLUG_DSP
  void ProcessBlock(iplug::sample** inputs, iplug::sample** outputs,
                    int num_frames) override;
  void OnReset() override;
  void OnActivate(bool enable) override;
  void GetBusName(iplug::ERoute direction, int bus_index, int num_buses,
                  WDL_String& name) const override;
#endif

 private:
  static constexpr int kMaxIn = 4;  // Main L/R + sidechain L/R.
  static constexpr int kMaxOut = 2;
  // Meter channels: main in L/R, sidechain L/R, out L/R.
  static constexpr int kNumMeterChannels = kMaxIn + kMaxOut;

  void InitParams();
  void MakeFactoryPresets();
  ParamValues CurrentValues() const;
  // Moves every parameter to `values` as edits from the UI (one undo step).
  void ApplyValues(const ParamValues& values);
  // Applies undo/redo changes (not recorded).
  void ApplyChanges(const std::vector<ParamChange>& changes);
  void SetCurrentPreset(const PresetRef& ref);
  // UI thread: applies a pending host state restore to the undo history and
  // the preset snapshot.
  void SyncUiState();
  void UpdateLatency();
  // Logic, GarageBand or MainStage: they pass the main input on an unused
  // sidechain and only re-read latency when the transport starts.
  bool LogicFamilyHost() const;
  // UI thread: moves Output Gain by a completed Gain Match.
  void ApplyGainMatch();
  void UpdateConnections();
  void AccumulatePeak(int meter_channel, const iplug::sample* data,
                      int num_frames);

  const std::unique_ptr<Engine> engine_ = std::make_unique<Engine>();
  // Logs block timing and glitches to Logs/audio.log beside the presets.
  std::unique_ptr<AudioDiagnostics> diag_;
  // In L/R, SC L/R, out L/R, mono analyzer buffer.
  std::array<std::vector<float>, 7> scratch_;
  std::atomic<bool> params_dirty_{true};
  LookaheadGate lookahead_gate_;  // Audio thread.
  MatchCurves audio_match_{};        // Audio thread: the engine's curves,
  unsigned audio_match_epoch_ = ~0u;  // as of this match_epoch_.
  bool mono_output_ = false;
  bool host_bypassed_ = false;  // The host's bypass (audio thread).
  // Bypass or a listen mode is on, which holds Gain Match (audio thread).
  bool listening_ = false;
  GainMatch gain_match_;  // Audio thread.
  // UI -> audio: 1 starts a Gain Match, 2 cancels it.  Audio -> UI: its
  // progress (-1 when idle) and, once done, the correction.
  std::atomic<int> match_command_{0};
  std::atomic<float> match_progress_{-1.f};
  std::atomic<bool> match_done_{false};
  std::atomic<float> match_db_{0.f};
  GainMatchResult last_match_;  // UI thread.

  std::array<bool, kMaxIn> in_connected_{};
  std::array<bool, kMaxOut> out_connected_{};
  std::atomic<bool> layout_changed_{true};

  // Audio thread -> UI: max |sample| per channel since the UI last read it,
  // and the latest dynamics control value per group.
  std::array<std::atomic<float>, kNumMeterChannels> peaks_{};
  std::array<std::atomic<float>, kNumGroups> group_controls_{};
  // Each band's applied controls and Vocoder shape, and each Spectrum
  // group's band levels.
  std::array<std::array<std::atomic<float>, 2>, kNumBands> band_controls_{};
  std::array<std::array<std::atomic<float>, kVocoderBands>, kNumBands>
      vocoder_shapes_{};
  std::array<std::array<std::atomic<float>, kSpectralBands>, kNumGroups>
      group_spectra_{};
  std::array<std::atomic<float>, kNumGroups> group_tracked_{};
  std::array<std::atomic<bool>, kNumGroups> group_voiced_{};
  std::atomic<bool> transport_started_{false};
  std::atomic<bool> editor_open_{false};
  SpscRing<float, 32768> analyzer_pre_;
  SpscRing<float, 32768> analyzer_post_;
  SpscRing<float, 32768> analyzer_sc_;
  SpscRing<DetectorFrame, 1024> detector_frames_;
  bool transport_was_running_ = false;
#if defined(APP_API)
  const bool test_signal_ = std::getenv("EEQ_TEST_SIGNAL") != nullptr;
  std::thread test_thread_;
  std::atomic<bool> test_stop_{false};
  uint32_t test_seed_ = 1;  // EEQ_TEST_SIGNAL.
  double test_lp_ = 0.0;
  int64_t test_phase_ = 0;
#endif

  // The preset the settings came from and the A/B comparison; written by
  // UnserializeState (any thread) and the UI.
  mutable std::mutex preset_mutex_;
  PresetRef current_preset_;
  AbState compare_;
  // The bands' Match curves, also guarded by preset_mutex_; bumped on every
  // change, for the audio thread's copy.
  MatchCurves match_{};
  std::atomic<unsigned> match_epoch_{0};
  std::atomic<bool> state_restored_{false};
  // Bumped on every parameter change (any thread).
  std::atomic<unsigned> param_epoch_{0};

  // UI thread.
  PresetLibrary presets_;
  std::optional<ParamValues> preset_values_;  // The current preset's,
  MatchCurves preset_match_{};               // and its curves.
  PresetRef preset_values_ref_;
  unsigned modified_epoch_ = ~0u;
  bool modified_ = false;
  UndoHistory undo_;
  UndoHistory other_undo_;  // The other A/B slot's.
  bool applying_undo_ = false;
  // Set while presets and undo apply values, which skip the UI detents.
  bool exact_values_ = false;
  int selected_band_ = 0;
  std::unique_ptr<Editor> editor_;
  // The editor window's size, kept across close and reopen.
  int editor_width_ = PLUG_WIDTH;
  int editor_height_ = PLUG_HEIGHT;
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_PLUGIN_EVERYTHING_EQ_H_
