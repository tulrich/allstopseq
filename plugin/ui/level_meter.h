#ifndef EVERYTHINGEQ_PLUGIN_UI_LEVEL_METER_H_
#define EVERYTHINGEQ_PLUGIN_UI_LEVEL_METER_H_

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <string>

#include "IControl.h"
#include "plugin/ui/theme.h"

namespace eeq {

// Vertical segmented peak meter (ABOUT.md §4): green below -12 dBFS, yellow
// up to 0 dBFS, red above, with the name underneath.  The scale runs to +6 dBFS
// because float signals can exceed full scale.  A numeric readout on top shows
// the recent peak; once any peak exceeds 0 dBFS it latches (red) until clicked
// or ResetClip() is called (e.g. on transport start).
//
// UI thread only.  Feed it per-channel linear peaks gathered since the last
// call with AddPeaks(); ballistics are computed from wall-clock time.
class LevelMeter final : public iplug::igraphics::IControl {
 public:
  static constexpr int kMaxChannels = 4;
  static constexpr float kMinDb = -60.f;
  static constexpr float kMaxDb = 6.f;
  static constexpr float kYellowDb = -12.f;
  static constexpr float kRedDb = 0.f;
  static constexpr float kFallDbPerSec = 20.f;
  static constexpr float kHoldSec = 1.5f;

  LevelMeter(const iplug::igraphics::IRECT& bounds, const char* label,
             int num_channels)
      : IControl(bounds),
        label_(label),
        num_channels_(std::clamp(num_channels, 1, kMaxChannels)) {
    // A quick second click arrives as a double-click; count it as a click.
    mDblAsSingleClick = true;
    level_db_.fill(kMinDb);
    hold_db_.fill(kMinDb);
    hold_age_.fill(0.f);
    active_.fill(true);
    SetTooltip("Click to reset the peak readout");
  }

  void SetChannelActive(int ch, bool active) {
    if (ch < num_channels_ && active_[ch] != active) {
      active_[ch] = active;
      SetDirty(false);
    }
  }

  void AddPeaks(const float* linear_peaks) {
    const auto now = std::chrono::steady_clock::now();
    float dt = last_update_.time_since_epoch().count()
                   ? std::chrono::duration<float>(now - last_update_).count()
                   : 0.f;
    dt = std::min(dt, 0.25f);
    last_update_ = now;

    for (int ch = 0; ch < num_channels_; ++ch) {
      const float db =
          linear_peaks[ch] > 0.f ? 20.f * std::log10(linear_peaks[ch]) : -200.f;
      level_db_[ch] =
          std::max(db, std::max(level_db_[ch] - kFallDbPerSec * dt, -200.f));
      if (db >= hold_db_[ch]) {
        hold_db_[ch] = db;
        hold_age_[ch] = 0.f;
      } else if ((hold_age_[ch] += dt) > kHoldSec) {
        hold_db_[ch] = std::max(hold_db_[ch] - kFallDbPerSec * dt, -200.f);
      }
      if (db > kRedDb) clipped_ = true;
      if (clipped_) latched_db_ = std::max(latched_db_, db);
    }
    // Redrawn only when what it shows moves.
    const Shown shown = ShownState();
    if (shown != shown_) {
      shown_ = shown;
      SetDirty(false);
    }
  }

  void ResetClip() {
    clipped_ = false;
    latched_db_ = -200.f;
    hold_db_.fill(-200.f);
    SetDirty(false);
  }

  void OnMouseDown(float x, float y,
                   const iplug::igraphics::IMouseMod& mod) override {
    ResetClip();
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    namespace ig = iplug::igraphics;
    const ig::IText label_text =
        theme::Text(theme::kName, ig::COLOR_LIGHT_GRAY, ig::EAlign::Center);

    ig::IRECT r = mRECT;
    // Peak readout on top, name underneath the bars.
    const ig::IRECT readout_rect = r.ReduceFromTop(18.f).GetPadded(-1.f);
    const ig::IRECT label_rect = r.ReduceFromBottom(16.f);
    r.ReduceFromTop(8.f);  // Room for the +6 label.
    r.ReduceFromBottom(4.f);
    const ig::IRECT scale_rect = r.ReduceFromLeft(4.f);
    bars_rect_ = r;

    g.DrawText(label_text, label_.c_str(), label_rect);

    // Scale ticks, unlabeled (the colors mark -12 and 0 dBFS); 0 dBFS is
    // the longest.
    for (float db : {6.f, 0.f, -6.f, -12.f, -24.f, -36.f, -48.f, -60.f}) {
      const float y = DbToY(db);
      g.DrawLine(ig::COLOR_GRAY.WithOpacity(0.6f),
                 db == 0.f ? scale_rect.L : scale_rect.R - 2.5f, y,
                 scale_rect.R, y);
    }

    // Bars.
    constexpr float kSegmentGap = 1.f;
    constexpr float kBarGap = 2.f;
    const float bar_width =
        (bars_rect_.W() - kBarGap * (num_channels_ - 1)) / num_channels_;
    for (int ch = 0; ch < num_channels_; ++ch) {
      const float x0 = bars_rect_.L + ch * (bar_width + kBarGap);
      const ig::IRECT bar(x0, bars_rect_.T, x0 + bar_width, bars_rect_.B);
      g.FillRect(ig::IColor(255, 18, 18, 20), bar);
      if (!active_[ch]) continue;
      // The segments as one path per zone and state: a few fills per bar
      // rather than one per segment.
      for (int zone = 0; zone < 3; ++zone) {
        for (const bool lit : {false, true}) {
          bool any = false;
          g.PathClear();
          for (float top = bars_rect_.B - kSegmentPitch;
               top >= bars_rect_.T - 0.5f; top -= kSegmentPitch) {
            const float segment_db = YToDb(top + 0.5f * kSegmentPitch);
            if (Zone(segment_db) != zone ||
                (segment_db <= level_db_[ch]) != lit) {
              continue;
            }
            g.PathRect(
                ig::IRECT(bar.L, top, bar.R, top + kSegmentPitch - kSegmentGap));
            any = true;
          }
          if (any) {
            g.PathFill(ZoneColor(kZoneDb[zone]).WithOpacity(lit ? 1.f : 0.12f));
          }
        }
      }
      if (hold_db_[ch] > kMinDb) {
        const float y = DbToY(std::min(hold_db_[ch], kMaxDb));
        g.FillRect(ZoneColor(hold_db_[ch]),
                   ig::IRECT(bar.L, y - 1.f, bar.R, y + 1.f));
      }
    }

    // Peak readout.
    const float shown_db = ReadoutDb();
    g.FillRoundRect(
        clipped_ ? ig::IColor(255, 200, 30, 30) : ig::IColor(255, 30, 30, 34),
        readout_rect, 2.f);
    WDL_String s;
    if (shown_db <= -100.f) {
      s.Set("-inf");
    } else {
      s.SetFormatted(16, "%.1f", shown_db);
    }
    g.DrawText(ig::IText(theme::kSmall, ig::COLOR_WHITE, "Roboto-Regular",
                         ig::EAlign::Center),
               s.Get(), readout_rect);
  }

 private:
  // What Draw shows, in its own resolution: each bar's lit segments and
  // hold line (in pixels), the readout (0.1 dB) and the clip latch.
  using Shown = std::array<int, 2 * kMaxChannels + 2>;
  static constexpr float kSegmentPitch = 3.f;

  float ReadoutDb() const {
    float db = -200.f;
    for (int ch = 0; ch < num_channels_; ++ch) {
      if (active_[ch]) db = std::max(db, hold_db_[ch]);
    }
    return clipped_ ? latched_db_ : db;
  }
  Shown ShownState() const {
    Shown s{};
    for (int ch = 0; ch < num_channels_; ++ch) {
      int lit = 0;  // As Draw lights them.
      for (float top = bars_rect_.B - kSegmentPitch; top >= bars_rect_.T - 0.5f;
           top -= kSegmentPitch) {
        if (YToDb(top + 0.5f * kSegmentPitch) <= level_db_[ch]) ++lit;
      }
      s[2 * ch] = lit;
      s[2 * ch + 1] =
          hold_db_[ch] > kMinDb ? static_cast<int>(std::lround(
                                      DbToY(std::min(hold_db_[ch], kMaxDb))))
                                : -1;
    }
    const float readout = ReadoutDb();
    s[2 * kMaxChannels] =
        readout <= -100.f ? -100000 : static_cast<int>(std::lround(readout * 10));
    s[2 * kMaxChannels + 1] = clipped_;
    return s;
  }

  float DbToY(float db) const {
    const float u =
        (std::clamp(db, kMinDb, kMaxDb) - kMinDb) / (kMaxDb - kMinDb);
    return bars_rect_.B - u * bars_rect_.H();
  }
  float YToDb(float y) const {
    return kMinDb + (bars_rect_.B - y) / bars_rect_.H() * (kMaxDb - kMinDb);
  }

  // 0 green, 1 yellow, 2 red; kZoneDb is a level in each.
  static int Zone(float db) { return db > kRedDb ? 2 : db > kYellowDb ? 1 : 0; }
  static constexpr float kZoneDb[3] = {kYellowDb - 1.f, kRedDb - 1.f,
                                       kRedDb + 1.f};

  static iplug::igraphics::IColor ZoneColor(float db) {
    if (db > kRedDb) return iplug::igraphics::IColor(255, 235, 50, 45);
    if (db > kYellowDb) return iplug::igraphics::IColor(255, 235, 200, 40);
    return iplug::igraphics::IColor(255, 60, 200, 90);
  }

  std::string label_;
  int num_channels_ = 0;
  std::array<float, kMaxChannels> level_db_{};
  std::array<float, kMaxChannels> hold_db_{};
  std::array<float, kMaxChannels> hold_age_{};
  std::array<bool, kMaxChannels> active_{};
  bool clipped_ = false;
  float latched_db_ = -200.f;
  Shown shown_{};
  iplug::igraphics::IRECT bars_rect_;
  std::chrono::steady_clock::time_point last_update_{};
};

}  // namespace eeq

#endif  // EVERYTHINGEQ_PLUGIN_UI_LEVEL_METER_H_
