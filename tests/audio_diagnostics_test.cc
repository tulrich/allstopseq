// The plug-in's audio diagnostics log (plugin/audio_diagnostics.h).

#include "plugin/audio_diagnostics.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "dsp/common/math.h"

namespace eeq::test {

TEST_CASE("Audio diagnostics log dropouts and summaries", "[diagnostics]") {
  const std::filesystem::path file = std::filesystem::temp_directory_path() /
                                     "eeq_tests" / "diagnostics" / "audio.log";
  std::filesystem::remove(file);
  constexpr double kFs = 48000.0;
  constexpr int kN = 256;
  {
    AudioDiagnostics diag(file);
    diag.NoteLatency(0);
    std::vector<float> l(kN), r(kN);
    const float* in[2] = {l.data(), r.data()};
    int64_t t = 0;
    const int blocks = static_cast<int>(2.0 * kFs / kN);
    for (int b = 0; b < blocks; ++b) {
      for (int i = 0; i < kN; ++i, ++t) {
        l[i] = r[i] = 0.5f * static_cast<float>(
                                 std::sin(2.0 * kPi * 220.0 * t / kFs));
      }
      std::vector<float> ol = l, orr = r;
      if (b == blocks / 2) {  // A dropped block.
        std::fill(ol.begin(), ol.end(), 0.f);
        std::fill(orr.begin(), orr.end(), 0.f);
      }
      if (b == blocks / 2 + 20) {  // The right channel alone drops out.
        std::fill(orr.begin(), orr.end(), 0.f);
      }
      const float* out[2] = {ol.data(), orr.data()};
      diag.BeginBlock(kN, kFs);
      diag.SetLayout(0x33);
      diag.EndBlock(in, out, kN, b == 0, 1000);
    }
  }
  std::ifstream f(file);
  std::stringstream text;
  text << f.rdbuf();
  const std::string log = text.str();
  INFO(log);
  REQUIRE(log.find("opened") != std::string::npos);
  REQUIRE(log.find("latency 0 samples") != std::string::npos);
  auto count = [&](const std::string& s) {
    int n = 0;
    for (size_t p = log.find(s); p != std::string::npos; p = log.find(s, p + 1))
      ++n;
    return n;
  };
  REQUIRE(count("silent-output-L x1") == 1);
  REQUIRE(count("silent-output-R x1") == 2);
  REQUIRE(log.find("boundary-click") != std::string::npos);
  REQUIRE(log.find("48000Hz blocks") != std::string::npos);
  REQUIRE(log.find("in LR sc -- out LR") != std::string::npos);
  REQUIRE(log.find("closed") != std::string::npos);
}

}  // namespace eeq::test
