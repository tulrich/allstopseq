#include "plugin/audio_diagnostics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <system_error>

namespace eeq {
namespace {

constexpr double kWindowSeconds = 0.25;  // Of audio per record.
constexpr int kRecordsPerLine = 4;       // A summary line per second.
constexpr std::uintmax_t kMaxFileBytes = 8u << 20;

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

double Dbfs(float peak) {
  return 20.0 * std::log10(std::max(peak, 1e-6f));
}

// "in LR sc -- out LR".
std::string LayoutText(int bits) {
  if (bits < 0) return "?";
  std::string s = "in ";
  const char* names = "LRLRLR";
  for (int i = 0; i < 6; ++i) {
    if (i == 2) s += " sc ";
    if (i == 4) s += " out ";
    s += bits & (1 << i) ? names[i] : '-';
  }
  return s;
}

// Every instance's lines go through one lock, so they don't interleave.
std::mutex& FileMutex() {
  static std::mutex m;
  return m;
}

}  // namespace

AudioDiagnostics::AudioDiagnostics(std::filesystem::path file)
    : file_(std::move(file)) {
  static std::atomic<int> instances{0};
  instance_ = ++instances;
  writer_ = std::thread([this] { Run(); });
  Event("opened (log " + file_.string() + ")");
}

AudioDiagnostics::~AudioDiagnostics() {
  Event("closed");
  {
    std::lock_guard<std::mutex> lock(wake_mutex_);
    stop_ = true;
  }
  wake_.notify_one();
  writer_.join();
}

void AudioDiagnostics::BeginBlock(int num_frames, double sample_rate) {
  const int64_t now = NowNs();
  block_start_ns_ = now;
  if (window_.blocks == 0) {
    window_.start_ns = now;
    window_.min_frames = window_.max_frames = num_frames;
    window_.sample_rate = sample_rate;
  }
  if (last_start_ns_ != 0 && last_duration_s_ > 0.0) {
    const double gap_s = (now - last_start_ns_) * 1e-9;
    window_.max_gap_ms = std::max(window_.max_gap_ms, gap_s * 1e3);
    window_.max_gap_ratio =
        std::max(window_.max_gap_ratio, gap_s / last_duration_s_);
  }
  last_start_ns_ = now;
  last_duration_s_ = sample_rate > 0.0 ? num_frames / sample_rate : 0.0;
}

void AudioDiagnostics::EndBlock(const float* const in[2],
                                const float* const out[2], int num_frames,
                                bool rebuilt, int64_t rebuild_ns) {
  const int64_t now = NowNs();
  Record& w = window_;
  ++w.blocks;
  w.frames += num_frames;
  w.min_frames = std::min(w.min_frames, num_frames);
  w.max_frames = std::max(w.max_frames, num_frames);
  const double elapsed_s = (now - block_start_ns_) * 1e-9;
  w.load_sum += elapsed_s;
  if (last_duration_s_ > 0.0) {
    w.max_load = std::max(w.max_load, elapsed_s / last_duration_s_);
  }
  if (rebuilt) {
    ++w.rebuilds;
    w.max_rebuild_ms = std::max(w.max_rebuild_ms, rebuild_ns * 1e-6);
  }
  if (num_frames > 0) {
    for (int c = 0; c < 2; ++c) {
      float in_peak = 0.f, out_peak = 0.f, max_step = 0.f;
      const float* y = out[c];
      for (int i = 0; i < num_frames; ++i) {
        in_peak = std::max(in_peak, std::fabs(in[c][i]));
        if (!std::isfinite(y[i])) {
          ++w.nonfinite;
          continue;
        }
        out_peak = std::max(out_peak, std::fabs(y[i]));
        if (i > 0) max_step = std::max(max_step, std::fabs(y[i] - y[i - 1]));
      }
      if (have_last_ && std::isfinite(y[0])) {
        const float boundary = std::fabs(y[0] - last_out_[c]);
        if (boundary > 0.02f && boundary > 3.f * max_step) {
          ++w.boundary_clicks;
          w.max_boundary_step = std::max(w.max_boundary_step, boundary);
        }
      }
      last_out_[c] = std::isfinite(y[num_frames - 1]) ? y[num_frames - 1] : 0.f;
      if (out_peak == 0.f && in_peak > 1e-4f) ++w.silent_blocks[c];
      w.in_peak[c] = std::max(w.in_peak[c], in_peak);
      w.out_peak[c] = std::max(w.out_peak[c], out_peak);
    }
    have_last_ = true;
  }
  if (w.sample_rate > 0.0 && w.frames >= kWindowSeconds * w.sample_rate) {
    Flush();
  }
}

void AudioDiagnostics::Flush() {
  records_.Push(window_);  // Dropped if the writer has fallen behind.
  window_ = Record{};
}

void AudioDiagnostics::Event(const std::string& text) {
  Write(Stamp(NowNs()) + " #" + std::to_string(instance_) + " " + text);
}

std::string AudioDiagnostics::Stamp(int64_t steady_ns) const {
  // The wall-clock time of a steady_clock reading.
  const auto wall = std::chrono::time_point_cast<
      std::chrono::system_clock::duration>(
      std::chrono::system_clock::now() -
      std::chrono::nanoseconds(NowNs() - steady_ns));
  const std::time_t t = std::chrono::system_clock::to_time_t(wall);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  const int ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          wall.time_since_epoch())
          .count() %
      1000);
  char out[32];
  std::snprintf(out, sizeof(out), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min,
                tm.tm_sec, ms);
  return out;
}

void AudioDiagnostics::Write(const std::string& line) {
  std::lock_guard<std::mutex> lock(FileMutex());
  std::error_code ec;
  std::filesystem::create_directories(file_.parent_path(), ec);
  if (std::filesystem::file_size(file_, ec) > kMaxFileBytes && !ec) {
    std::filesystem::path old = file_;
    old += ".1";
    std::filesystem::rename(file_, old, ec);
  }
  std::ofstream f(file_, std::ios::app);
  f << line << '\n';
}

void AudioDiagnostics::Run() {
  Record sum;
  int summed = 0;
  int logged_latency = -1;
  for (bool stopping = false; !stopping;) {
    {
      std::unique_lock<std::mutex> lock(wake_mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(250),
                     [this] { return stop_; });
      stopping = stop_;  // After writing what's left.
    }
    if (const int latency = latency_.load(std::memory_order_relaxed);
        latency != logged_latency) {
      logged_latency = latency;
      Event("latency " + std::to_string(latency) + " samples");
    }
    Record r;
    while (records_.Pop(&r, 1) == 1) {
      const std::string head = Stamp(r.start_ns) + " #" +
                               std::to_string(instance_) + " ";
      // A window that looks wrong gets its own line.
      std::string problems;
      char buf[160];
      if (r.max_load > 0.5) {
        std::snprintf(buf, sizeof(buf), " slow-block %.0f%%",
                      100.0 * r.max_load);
        problems += buf;
      }
      if (r.max_gap_ratio > 3.0 && r.max_gap_ms > 10.0) {
        std::snprintf(buf, sizeof(buf), " late-callback %.1fms (%.1fx)",
                      r.max_gap_ms, r.max_gap_ratio);
        problems += buf;
      }
      if (r.boundary_clicks > 0) {
        std::snprintf(buf, sizeof(buf), " boundary-click x%d (step %.3f)",
                      r.boundary_clicks, r.max_boundary_step);
        problems += buf;
      }
      for (int ch = 0; ch < 2; ++ch) {
        if (r.silent_blocks[ch] > 0) {
          std::snprintf(buf, sizeof(buf), " silent-output-%c x%d",
                        ch == 0 ? 'L' : 'R', r.silent_blocks[ch]);
          problems += buf;
        }
      }
      if (r.nonfinite > 0) {
        std::snprintf(buf, sizeof(buf), " nan/inf x%d", r.nonfinite);
        problems += buf;
      }
      if (r.oversized > 0) {
        std::snprintf(buf, sizeof(buf), " oversized-block x%d", r.oversized);
        problems += buf;
      }
      if (r.unprepared > 0) {
        std::snprintf(buf, sizeof(buf), " unprepared-block x%d",
                      r.unprepared);
        problems += buf;
      }
      if (r.layout_changes > 0) {
        problems += " layout " + LayoutText(r.layout);
      }
      if (r.max_rebuild_ms > 1.0) {
        std::snprintf(buf, sizeof(buf), " slow-rebuild %.2fms",
                      r.max_rebuild_ms);
        problems += buf;
      }
      if (!problems.empty()) Write(head + "!" + problems);

      if (summed == 0) {
        sum = r;
      } else {
        sum.blocks += r.blocks;
        sum.frames += r.frames;
        sum.min_frames = std::min(sum.min_frames, r.min_frames);
        sum.max_frames = std::max(sum.max_frames, r.max_frames);
        sum.max_load = std::max(sum.max_load, r.max_load);
        sum.load_sum += r.load_sum;
        sum.max_gap_ms = std::max(sum.max_gap_ms, r.max_gap_ms);
        sum.max_gap_ratio = std::max(sum.max_gap_ratio, r.max_gap_ratio);
        sum.rebuilds += r.rebuilds;
        sum.max_rebuild_ms = std::max(sum.max_rebuild_ms, r.max_rebuild_ms);
        for (int ch = 0; ch < 2; ++ch) {
          sum.in_peak[ch] = std::max(sum.in_peak[ch], r.in_peak[ch]);
          sum.out_peak[ch] = std::max(sum.out_peak[ch], r.out_peak[ch]);
          sum.sc_peak[ch] = std::max(sum.sc_peak[ch], r.sc_peak[ch]);
        }
        sum.layout = r.layout;
      }
      if (++summed == kRecordsPerLine) {
        const double audio_s = sum.frames / std::max(sum.sample_rate, 1.0);
        std::snprintf(
            buf, sizeof(buf),
            "%.0fHz blocks %d n %d-%d load avg %.1f%% max %.1f%% gap max "
            "%.1fms (%.1fx) rebuilds %d in %.1f %.1f sc %.1f %.1f out %.1f "
            "%.1f dBFS",
            sum.sample_rate, sum.blocks, sum.min_frames, sum.max_frames,
            100.0 * sum.load_sum / std::max(audio_s, 1e-9),
            100.0 * sum.max_load, sum.max_gap_ms, sum.max_gap_ratio,
            sum.rebuilds, Dbfs(sum.in_peak[0]), Dbfs(sum.in_peak[1]),
            Dbfs(sum.sc_peak[0]), Dbfs(sum.sc_peak[1]), Dbfs(sum.out_peak[0]),
            Dbfs(sum.out_peak[1]));
        Write(Stamp(sum.start_ns) + " #" + std::to_string(instance_) + " " +
              buf + " " + LayoutText(sum.layout));
        summed = 0;
      }
    }
  }
}

}  // namespace eeq
