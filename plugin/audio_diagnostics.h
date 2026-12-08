#ifndef ALLSTOPSEQ_PLUGIN_AUDIO_DIAGNOSTICS_H_
#define ALLSTOPSEQ_PLUGIN_AUDIO_DIAGNOSTICS_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "dsp/common/spsc_ring.h"

namespace eeq {

// A log for chasing dropouts and crackles in a host: the audio thread
// measures each block (how long it took against its duration, the gap since
// the previous block, jumps between samples, silent or non-finite output)
// and a background thread writes a line per second, plus one for each
// quarter second that looks wrong, and the events other threads report
// (resets, state loads, latency changes).  Lines carry the wall-clock time,
// so a glitch heard at 14:32:05 can be found.  Every instance in the
// process appends to the same file, its lines tagged with the instance's
// number.
class AudioDiagnostics {
 public:
  explicit AudioDiagnostics(std::filesystem::path file);
  ~AudioDiagnostics();
  AudioDiagnostics(const AudioDiagnostics&) = delete;
  AudioDiagnostics& operator=(const AudioDiagnostics&) = delete;

  const std::filesystem::path& file() const { return file_; }

  // Audio thread, around each host block.  `in` and `out` are the main
  // channels (out may alias in); `rebuilt` says the engine parameters were
  // rebuilt in this block, taking rebuild_ns.
  void BeginBlock(int num_frames, double sample_rate);
  void EndBlock(const float* const in[2], const float* const out[2],
                int num_frames, bool rebuilt, int64_t rebuild_ns);
  // Audio thread: something unusual in this block (a host block larger than
  // prepared, a block before OnReset), counted in the next record.
  void CountOversizedBlock() { ++window_.oversized; }
  // Audio thread, before EndBlock: the sidechain as the engine gets it
  // (silent when the host passes the main input on it, see ProcessBlock).
  void NoteSidechain(const float* const sc[2], int num_frames) {
    for (int c = 0; c < 2; ++c) {
      for (int i = 0; i < num_frames; ++i) {
        const float a = sc[c][i] < 0.f ? -sc[c][i] : sc[c][i];
        if (a > window_.sc_peak[c]) window_.sc_peak[c] = a;
      }
    }
  }
  void CountUnpreparedBlock() { ++window_.unprepared; }
  // Audio thread: the host's channel connections (bits 0-3 main and
  // sidechain in, 4-5 out), logged when they change.
  void SetLayout(int bits) {
    if (bits != layout_) ++window_.layout_changes;
    layout_ = bits;
    window_.layout = bits;
  }

  // Any thread: the latency reported to the host, logged when it changes.
  void NoteLatency(int samples) {
    latency_.store(samples, std::memory_order_relaxed);
  }

  // Any thread but the audio thread: a line now.
  void Event(const std::string& text);

 private:
  struct Record {
    int64_t start_ns = 0;  // steady_clock, of the window's first block.
    int blocks = 0;
    int64_t frames = 0;
    int min_frames = 0, max_frames = 0;
    double sample_rate = 0.0;
    double max_load = 0.0;   // Processing time / block duration.
    double load_sum = 0.0;   // Of processing time, s.
    double max_gap_ms = 0.0;      // Between block starts.
    double max_gap_ratio = 0.0;   // Gap / the previous block's duration.
    int rebuilds = 0;
    double max_rebuild_ms = 0.0;
    float in_peak[2] = {0.f, 0.f}, out_peak[2] = {0.f, 0.f};  // L, R.
    float sc_peak[2] = {0.f, 0.f};
    // Steps between the last sample of a block and the first of the next
    // that are much larger than any step inside the block: the mark of a
    // dropout or a discontinuity at a block boundary.
    int boundary_clicks = 0;
    float max_boundary_step = 0.f;
    // Blocks with a channel's output all zero while its input isn't.
    int silent_blocks[2] = {0, 0};
    int nonfinite = 0;      // NaN or Inf output samples.
    int oversized = 0, unprepared = 0;
    int layout = -1, layout_changes = 0;
  };

  void Flush();  // Audio thread: pushes the window.
  void Run();    // Writer thread.
  void Write(const std::string& line);
  std::string Stamp(int64_t steady_ns) const;

  std::filesystem::path file_;
  int instance_ = 0;

  // Audio thread.
  Record window_;
  int64_t block_start_ns_ = 0;
  int64_t last_start_ns_ = 0;
  double last_duration_s_ = 0.0;
  float last_out_[2] = {0.f, 0.f};
  bool have_last_ = false;
  int layout_ = -1;
  SpscRing<Record, 64> records_;

  std::atomic<int> latency_{-1};

  std::mutex wake_mutex_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::thread writer_;
};

}  // namespace eeq

#endif  // ALLSTOPSEQ_PLUGIN_AUDIO_DIAGNOSTICS_H_
