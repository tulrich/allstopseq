#include "model/match_curve.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "dsp/bands/match.h"
#include "model/spectrum_analyzer.h"
#include "model/wav.h"

namespace eeq {
namespace {

// Each point averages the power within half a spacing either side.
constexpr double kHalfWindowOct = 0.5 * kMatchSpacingOct;
// FFT length bounds for impulse responses: at least ~0.7 Hz bins at 48 kHz,
// so the lowest points average a few bins.
constexpr int kMinFftSize = 1 << 16;
constexpr int kMaxFftSize = 1 << 20;
constexpr double kFloorPower = 1e-12;  // -120 dB
// Measurement files larger than this aren't read.
constexpr std::uintmax_t kMaxTextBytes = 16u << 20;

void SetError(std::string* error, std::string message) {
  if (error) *error = std::move(message);
}

// Shifts the shape so its mean over the normalization range is 0 dB.
void Normalize(MatchShape& shape) {
  double sum = 0.0;
  int n = 0;
  for (int i = 0; i < kMatchBands; ++i) {
    const double hz = MatchBandHz(i);
    if (hz >= kMatchNormLoHz && hz <= kMatchNormHiHz) sum += shape[i], ++n;
  }
  const double mean = n > 0 ? sum / n : 0.0;
  for (float& v : shape) {
    v = static_cast<float>(std::clamp(v - mean, -kMatchMaxDb, kMatchMaxDb));
  }
}

}  // namespace

std::optional<MatchShape> MatchShapeFromPoints(
    std::vector<std::pair<double, double>> points) {
  std::erase_if(points, [](const auto& p) {
    return !(p.first > 0.0) || !std::isfinite(p.first) ||
           !std::isfinite(p.second);
  });
  if (points.size() < 2) return std::nullopt;
  std::sort(points.begin(), points.end());
  // dB at hz, linear in log frequency between points, held beyond them.
  auto at = [&](double hz) {
    if (hz <= points.front().first) return points.front().second;
    if (hz >= points.back().first) return points.back().second;
    const auto hi = std::upper_bound(
        points.begin(), points.end(), hz,
        [](double f, const auto& p) { return f < p.first; });
    const auto lo = hi - 1;
    const double t = std::log(hz / lo->first) / std::log(hi->first / lo->first);
    return lo->second + t * (hi->second - lo->second);
  };
  MatchShape shape{};
  for (int i = 0; i < kMatchBands; ++i) {
    // Power average of the curve over the point's window, sampled evenly
    // in log frequency (so dense and sparse files smooth alike).
    constexpr int kSamples = 16;
    const double center = MatchBandHz(i);
    double power = 0.0;
    for (int k = 0; k < kSamples; ++k) {
      const double oct = kHalfWindowOct * (2.0 * (k + 0.5) / kSamples - 1.0);
      power += std::pow(10.0, at(center * std::exp2(oct)) / 10.0);
    }
    shape[i] = static_cast<float>(
        10.0 * std::log10(std::max(power / kSamples, kFloorPower)));
  }
  Normalize(shape);
  return shape;
}

std::optional<MatchShape> MatchShapeFromImpulse(const std::vector<float>& ir,
                                                double sample_rate) {
  if (ir.empty() || !(sample_rate > 0.0)) return std::nullopt;
  int size = kMinFftSize;
  while (size < static_cast<int>(ir.size()) && size < kMaxFftSize) size *= 2;
  std::vector<std::complex<float>> data(size);
  const size_t n = std::min(ir.size(), static_cast<size_t>(size));
  double energy = 0.0;
  for (size_t i = 0; i < n; ++i) {
    data[i] = ir[i];
    energy += static_cast<double>(ir[i]) * ir[i];
  }
  if (!(energy > 0.0) || !std::isfinite(energy)) return std::nullopt;
  Fft(size).Forward(data);
  const double bin_hz = sample_rate / size;
  const int nyquist_bin = size / 2;
  MatchShape shape{};
  double last_db = 0.0;
  for (int i = 0; i < kMatchBands; ++i) {
    const double center = MatchBandHz(i);
    if (center >= 0.5 * sample_rate) {
      shape[i] = static_cast<float>(last_db);  // Held above Nyquist.
      continue;
    }
    int lo = static_cast<int>(
        std::ceil(center * std::exp2(-kHalfWindowOct) / bin_hz));
    int hi = static_cast<int>(
        std::floor(center * std::exp2(kHalfWindowOct) / bin_hz));
    lo = std::clamp(lo, 1, nyquist_bin);
    hi = std::clamp(hi, 1, nyquist_bin);
    if (hi < lo) lo = hi = std::clamp(
                     static_cast<int>(std::lround(center / bin_hz)), 1,
                     nyquist_bin);
    double power = 0.0;
    for (int k = lo; k <= hi; ++k) power += std::norm(data[k]);
    last_db = 10.0 * std::log10(std::max(power / (hi - lo + 1), kFloorPower));
    shape[i] = static_cast<float>(last_db);
  }
  Normalize(shape);
  return shape;
}

std::vector<std::pair<double, double>> ParseMeasurementText(
    std::string_view text) {
  std::vector<std::pair<double, double>> points;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find_first_of("\r\n", pos);
    if (end == std::string_view::npos) end = text.size();
    const std::string line(text.substr(pos, end - pos));
    pos = end + 1;
    const char* s = line.c_str();
    while (*s == ' ' || *s == '\t') ++s;
    if (!(std::isdigit(static_cast<unsigned char>(*s)) || *s == '.' ||
          *s == '+')) {
      continue;  // Header or comment.
    }
    char* after = nullptr;
    const double hz = std::strtod(s, &after);
    if (after == s) continue;
    s = after;
    while (*s == ' ' || *s == '\t' || *s == ',' || *s == ';') ++s;
    const double db = std::strtod(s, &after);
    if (after == s) continue;
    points.emplace_back(hz, db);
  }
  return points;
}

std::optional<MatchCurve> LoadMatchFile(const std::filesystem::path& path,
                                        bool invert, std::string* error) {
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  std::optional<MatchShape> shape;
  try {
    if (ext == ".wav" || ext == ".wave") {
      const wav::Audio a = wav::Read(path.string());
      std::vector<float> mid(a.l.size());
      for (size_t i = 0; i < mid.size(); ++i) mid[i] = 0.5f * (a.l[i] + a.r[i]);
      shape = MatchShapeFromImpulse(mid, a.sample_rate);
      if (!shape) {
        SetError(error, "the impulse response is silent");
        return std::nullopt;
      }
    } else {
      std::error_code ec;
      if (std::filesystem::file_size(path, ec) > kMaxTextBytes || ec) {
        SetError(error, "cannot read " + path.filename().string());
        return std::nullopt;
      }
      std::ifstream f(path, std::ios::binary);
      if (!f) {
        SetError(error, "cannot read " + path.filename().string());
        return std::nullopt;
      }
      const std::string text((std::istreambuf_iterator<char>(f)),
                             std::istreambuf_iterator<char>());
      shape = MatchShapeFromPoints(ParseMeasurementText(text));
      if (!shape) {
        SetError(error, "no frequency / dB pairs in " +
                            path.filename().string());
        return std::nullopt;
      }
    }
  } catch (const std::exception& e) {
    SetError(error, e.what());
    return std::nullopt;
  }
  if (invert) {
    for (float& v : *shape) v = -v;
  }
  MatchCurve curve;
  const std::string name =
      path.stem().string() + (invert ? " (inverted)" : "");
  SetMatchCurve(curve, name.c_str(), *shape);
  return curve;
}

}  // namespace eeq
