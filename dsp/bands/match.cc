#include "dsp/bands/match.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "dsp/common/math.h"

namespace eeq {
namespace {

// Fit grid: points per band spacing, and how far (octaves) a bell's effect
// is counted.
constexpr int kFitPointsPerBand = 4;
constexpr int kFitPoints = (kMatchBands - 1) * kFitPointsPerBand + 1;
constexpr double kFitReachOct = 5.0;
constexpr int kFitIterations = 12;
// Ridge on the gains, against oscillating neighbors.
constexpr double kFitRidge = 0.01;
// Gain changes smaller than this (dB) don't redesign a bell.
constexpr double kGainEpsilonDb = 0.005;

double BellQ() { return OctavesToQ(kMatchBellOctaves); }

// dB of the analog bell (DesignSvf's prototype) at f.
double BellDb(double f, double fc, double q, double gain_db) {
  const double a = std::pow(10.0, gain_db / 40.0), w = f / fc;
  const double re = 1.0 - w * w, num = w * a / q, den = w / (a * q);
  return 10.0 * std::log10((re * re + num * num) / (re * re + den * den));
}

using MatchOperator = std::array<std::array<double, kMatchBands>, kMatchBands>;

// Solves m x = b in place (Gaussian elimination with partial pivoting).
void Solve(MatchOperator& m,
           std::array<double, kMatchBands>& b) {
  constexpr int n = kMatchBands;
  for (int k = 0; k < n; ++k) {
    int p = k;
    for (int r = k + 1; r < n; ++r)
      if (std::abs(m[r][k]) > std::abs(m[p][k])) p = r;
    std::swap(m[k], m[p]);
    std::swap(b[k], b[p]);
    for (int r = k + 1; r < n; ++r) {
      const double f = m[r][k] / m[k][k];
      for (int c = k; c < n; ++c) m[r][c] -= f * m[k][c];
      b[r] -= f * b[k];
    }
  }
  for (int k = n - 1; k >= 0; --k) {
    double s = b[k];
    for (int c = k + 1; c < n; ++c) s -= m[k][c] * b[c];
    b[k] = s / m[k][k];
  }
}

// The fit linearized at flat gains: bell gains = LinearFit() x target at
// the band centers.  Max Boost fits a target's excess with it.
const MatchOperator& LinearFit() {
  static const MatchOperator op = [] {
    const double q = BellQ();
    // Each bell's dB per dB of gain at the fit points (exact for small
    // gains), and each fit point's interpolation from the centers.
    std::vector<std::array<double, kMatchBands>> jac(kFitPoints), interp(
                                                                     kFitPoints);
    for (int j = 0; j < kFitPoints; ++j) {
      const double hz = kMatchLoHz *
                        std::exp2(static_cast<double>(j) / kFitPointsPerBand *
                                  kMatchSpacingOct);
      for (int i = 0; i < kMatchBands; ++i)
        jac[j][i] = BellDb(hz, MatchBandHz(i), q, 0.01) / 0.01;
      const int i = j / kFitPointsPerBand;
      const double t =
          static_cast<double>(j % kFitPointsPerBand) / kFitPointsPerBand;
      interp[j][i] = 1.0 - t;
      if (i + 1 < kMatchBands) interp[j][i + 1] = t;
    }
    MatchOperator normal{}, rhs{};
    const double ridge =
        kFitRidge * static_cast<double>(kFitPoints) / kMatchBands;
    for (int a = 0; a < kMatchBands; ++a) {
      for (int b = 0; b < kMatchBands; ++b) {
        double n = a == b ? ridge : 0.0, r = 0.0;
        for (int j = 0; j < kFitPoints; ++j) {
          n += jac[j][a] * jac[j][b];
          r += jac[j][a] * interp[j][b];
        }
        normal[a][b] = n;
        rhs[a][b] = r;
      }
    }
    MatchOperator out{};
    for (int c = 0; c < kMatchBands; ++c) {
      MatchOperator m = normal;
      std::array<double, kMatchBands> col{};
      for (int a = 0; a < kMatchBands; ++a) col[a] = rhs[a][c];
      Solve(m, col);
      for (int a = 0; a < kMatchBands; ++a) out[a][c] = col[a];
    }
    return out;
  }();
  return op;
}

}  // namespace

void PrepareMatchTables() { LinearFit(); }

double MatchBandHz(int i) {
  return kMatchLoHz * std::exp2(i * kMatchSpacingOct);
}

MatchShape FitMatch(const MatchShape& db) {
  // Gauss-Newton on the dB error at the band centers and the points
  // between them (the target interpolated linearly in log frequency).
  const double q = BellQ();
  std::array<double, kFitPoints> hz{}, target{};
  for (int j = 0; j < kFitPoints; ++j) {
    const int i = j / kFitPointsPerBand;
    const double t = static_cast<double>(j % kFitPointsPerBand) /
                     kFitPointsPerBand;
    hz[j] = kMatchLoHz *
            std::exp2(static_cast<double>(j) / kFitPointsPerBand *
                      kMatchSpacingOct);
    target[j] = i + 1 < kMatchBands ? db[i] + t * (db[i + 1] - db[i]) : db[i];
  }
  std::array<double, kMatchBands> gains{};
  constexpr double kStep = 0.01;  // dB, for the numeric derivative.
  constexpr int kReach =
      static_cast<int>(kFitReachOct / kMatchSpacingOct) * kFitPointsPerBand;
  for (int iter = 0; iter < kFitIterations; ++iter) {
    std::array<double, kFitPoints> err = target;
    for (int i = 0; i < kMatchBands; ++i) {
      if (gains[i] == 0.0) continue;
      for (int j = std::max(0, i * kFitPointsPerBand - kReach);
           j < std::min(kFitPoints, i * kFitPointsPerBand + kReach + 1); ++j) {
        err[j] -= BellDb(hz[j], MatchBandHz(i), q, gains[i]);
      }
    }
    // Normal equations (J^T J + ridge) delta = J^T err - ridge gains.
    MatchOperator jtj{};
    std::array<double, kMatchBands> rhs{};
    std::array<std::array<double, 2 * kReach + 1>, kMatchBands> jac{};
    for (int i = 0; i < kMatchBands; ++i) {
      for (int k = 0; k < 2 * kReach + 1; ++k) {
        const int j = i * kFitPointsPerBand - kReach + k;
        if (j < 0 || j >= kFitPoints) continue;
        const double fc = MatchBandHz(i);
        jac[i][k] = (BellDb(hz[j], fc, q, gains[i] + kStep) -
                     BellDb(hz[j], fc, q, gains[i] - kStep)) /
                    (2.0 * kStep);
        rhs[i] += jac[i][k] * err[j];
      }
    }
    for (int a = 0; a < kMatchBands; ++a) {
      for (int b = a; b < kMatchBands; ++b) {
        // Overlapping columns only.
        const int offset = (b - a) * kFitPointsPerBand;
        double s = 0.0;
        for (int k = offset; k < 2 * kReach + 1; ++k)
          s += jac[a][k] * jac[b][k - offset];
        jtj[a][b] = jtj[b][a] = s;
      }
    }
    const double ridge =
        kFitRidge * static_cast<double>(kFitPoints) / kMatchBands;
    for (int a = 0; a < kMatchBands; ++a) {
      jtj[a][a] += ridge;
      rhs[a] -= ridge * gains[a];
    }
    Solve(jtj, rhs);
    for (int a = 0; a < kMatchBands; ++a)
      gains[a] = std::clamp(gains[a] + rhs[a], -kMaxGainDb, kMaxGainDb);
  }
  MatchShape out{};
  for (int i = 0; i < kMatchBands; ++i) out[i] = static_cast<float>(gains[i]);
  return out;
}

void SetMatchCurve(MatchCurve& curve, const char* name, const MatchShape& db) {
  curve.name.fill('\0');
  std::strncpy(curve.name.data(), name, curve.name.size() - 1);
  // Don't end on a partial UTF-8 sequence.
  size_t n = std::strlen(curve.name.data());
  if (n == curve.name.size() - 1) {
    while (n > 0 && (static_cast<unsigned char>(curve.name[n - 1]) & 0xC0) ==
                        0x80)
      curve.name[--n] = '\0';
    if (n > 0 && (static_cast<unsigned char>(curve.name[n - 1]) & 0xC0) == 0xC0)
      curve.name[--n] = '\0';
  }
  // At the resolution presets store, so that curves survive saving exactly.
  for (int i = 0; i < kMatchBands; ++i) {
    curve.db[i] = static_cast<float>(std::round(db[i] * 100.0) / 100.0);
  }
  curve.gains = FitMatch(curve.db);
}

void MatchDesigner::Prepare(double sample_rate) {
  fs_ = sample_rate;
  valid_ = false;
}

bool MatchDesigner::Update(const MatchCurve& curve, double shift,
                           double amount, double max_boost_db,
                           double level_db) {
  const double q = BellQ();
  bool changed = false;
  if (!valid_ || shift != shift_) {
    shift_ = shift;
    for (int i = 0; i < kMatchBands; ++i) {
      hz_[i] = MatchBandHz(i) * shift;
      g_[i] = std::tan(kPi * std::min(hz_[i], 0.45 * fs_) / fs_);
      qw_[i] = PrewarpQ(q, std::min(hz_[i], 0.45 * fs_), fs_);
    }
    design_.topology = BandTopology::kSerial;
    design_.num_cells = kMatchBands;
    changed = true;
  }
  if (!valid_ || amount != amount_ || max_boost_db != max_boost_db_ ||
      curve.gains != source_) {
    amount_ = amount;
    max_boost_db_ = max_boost_db;
    source_ = curve.gains;
    // The scaled fit, less the fit of the target's excess over Max Boost.
    const double scale = amount / 100.0;
    std::array<double, kMatchBands> excess{};
    bool any = false;
    for (int i = 0; i < kMatchBands; ++i) {
      excess[i] = std::max(scale * curve.db[i] - max_boost_db, 0.0);
      any |= excess[i] > 0.0;
    }
    const MatchOperator& fit = LinearFit();
    for (int i = 0; i < kMatchBands; ++i) {
      double g = scale * curve.gains[i];
      if (any) {
        for (int j = 0; j < kMatchBands; ++j) g -= fit[i][j] * excess[j];
      }
      target_[i] = std::clamp(g, -kMaxGainDb, kMaxGainDb);
    }
  }
  for (int i = 0; i < kMatchBands; ++i) {
    const double gain = hz_[i] > 0.45 * fs_ ? 0.0 : target_[i];
    if (valid_ && !changed &&
        std::abs(gain - applied_[i]) < kGainEpsilonDb) {
      continue;
    }
    applied_[i] = static_cast<float>(gain);
    SvfCoeffs& c = design_.cells[i];
    if (hz_[i] > fs_ / 6.0 && gain != 0.0) {
      c = DesignSvf(SvfShape::kBell, std::min(hz_[i], 0.45 * fs_), q, gain,
                    fs_);
    } else {
      // DesignCell's bilinear bell, from the cached g and prewarped Q.
      const double a = std::pow(10.0, gain / 40.0);
      c.g = g_[i];
      c.k = 1.0 / (qw_[i] * a);
      c.m0 = 1.0;
      c.m1 = c.k * (a * a - 1.0);
      c.m2 = 0.0;
    }
    changed = true;
  }
  if (!valid_ || level_db != level_db_) {
    level_db_ = level_db;
    design_.post_gain = DbToGain(level_db);
    changed = true;
  }
  valid_ = true;
  return changed;
}

BandDesign DesignMatch(const MatchCurve& curve, double shift, double amount,
                       double max_boost_db, double level_db,
                       double sample_rate) {
  MatchDesigner d;
  d.Prepare(sample_rate);
  d.Update(curve, shift, amount, max_boost_db, level_db);
  return d.design();
}

}  // namespace eeq
