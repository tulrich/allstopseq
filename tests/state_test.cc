// Phase 5: state serialization, preset files and undo history.

#include "model/state.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>

#include "dsp/bands/band_design.h"
#include "model/param_table.h"
#include "model/preset_library.h"
#include "model/presets.h"
#include "model/slot_mapping.h"
#include "model/undo_history.h"

namespace eeq::test {
namespace {

ParamValues RandomValues(uint32_t seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> unit(0.0, 1.0);
  ParamValues v{};
  for (int i = 0; i < kNumParams; ++i) {
    const ParamSpec& s = ParamTable()[i];
    v[i] = SanitizeParamValue(i, s.min + unit(rng) * (s.max - s.min));
  }
  // Options beyond the band type's choices don't survive a save (they are
  // clamped), so keep them in range.
  for (int b = 0; b < kNumBands; ++b) {
    const auto type =
        static_cast<BandType>(std::lround(v[BandParamId(b, BandField::kType)]));
    double& option = v[BandParamId(b, BandField::kOption)];
    option = std::min(option, std::max(0.0, OptionCount(type) - 1.0));
  }
  return v;
}

std::filesystem::path TempDir(const char* name) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "eeq_tests" / name;
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

}  // namespace

TEST_CASE("State round-trips exactly and deterministically", "[state]") {
  for (uint32_t seed = 1; seed <= 20; ++seed) {
    const ParamValues v = RandomValues(seed);
    const std::string s = SerializeState(v);
    const std::optional<ParamValues> back = DeserializeState(s);
    REQUIRE(back.has_value());
    REQUIRE(*back == v);
    REQUIRE(SerializeState(*back) == s);
  }
}

TEST_CASE("State keeps the A/B comparison", "[state]") {
  const ParamValues a = RandomValues(30), b = RandomValues(31);
  std::optional<AbState> compare = AbState{};
  // Unused (A active, B empty): left out, so it reads back as none.
  const std::string plain = SerializeState(a, {"Init", false});
  REQUIRE(SerializeState(a, {"Init", false}, AbState{}) == plain);
  REQUIRE(DeserializeState(plain, nullptr, &compare) == a);
  REQUIRE_FALSE(compare.has_value());

  const AbState saved{1, a, {"Mine", true}};
  PresetRef preset;
  const std::string s = SerializeState(b, {"Init", false}, saved);
  REQUIRE(DeserializeState(s, &preset, &compare) == b);
  REQUIRE(preset == PresetRef{"Init", false});
  REQUIRE(compare == saved);
  REQUIRE(SerializeState(b, preset, *compare) == s);
}

TEST_CASE("Invalid state is rejected", "[state]") {
  REQUIRE_FALSE(DeserializeState(""));
  REQUIRE_FALSE(DeserializeState("{}"));
  REQUIRE_FALSE(DeserializeState("[1, 2, 3]"));
  REQUIRE_FALSE(DeserializeState(
      R"({"format": "something-else", "version": 1, "params": {}})"));
  std::mt19937 rng(7);
  std::string junk(4096, '\0');
  for (char& c : junk) c = static_cast<char>(rng());
  REQUIRE_FALSE(DeserializeState(junk));
}

TEST_CASE("State tolerates missing, unknown and out-of-range keys", "[state]") {
  const std::optional<ParamValues> v = DeserializeState(R"({
      "format": "everythingeq-state", "version": 1,
      "params": {"band2.type": 7, "band2.x": 3.5, "global.output_gain_db": -99,
                 "band1.dyn_group": 2.4, "future.param": 1}})");
  REQUIRE(v.has_value());
  ParamValues expected = DefaultParamValues();
  expected[BandParamId(1, BandField::kType)] = static_cast<int>(BandType::kBp);
  expected[BandParamId(1, BandField::kX)] = 1.0;
  expected[GlobalParamId(GlobalField::kOutputGain)] = -12.0;
  expected[BandParamId(0, BandField::kDynGroup)] = 2;
  REQUIRE(*v == expected);
}

TEST_CASE("Dyn On decides whether a band follows its group", "[state]") {
  ParamValues v = DefaultParamValues();
  for (int b = 0; b < kNumBands; ++b) {
    REQUIRE(v[BandParamId(b, BandField::kDynGroup)] == b / 2);
    REQUIRE(v[BandParamId(b, BandField::kDynOn)] == 0);
  }
  // Off: no group and no range, whatever the parameters hold.
  v[BandParamId(2, BandField::kDynRange)] = 0.6;
  REQUIRE(BuildEngineParams(v, false).bands[2].dyn_group == -1);
  REQUIRE(BuildEngineParams(v, false).bands[2].dyn_range == 0.0);
  v[BandParamId(2, BandField::kDynOn)] = 1;
  REQUIRE(SubscribesTo(BuildEngineParams(v, false).bands[2], 1));
  // On with no range still follows the group (e.g. a band set up for the
  // user to turn up its Dyn Range), and survives a preset round trip.
  v[BandParamId(2, BandField::kDynRange)] = kSlotDefault;
  v[BandParamId(2, BandField::kDynGroup)] = 3;
  REQUIRE(SubscribesTo(BuildEngineParams(v, false).bands[2], 3));
  const ParamValues kept = ValuesFromEngineParams(BuildEngineParams(v, false));
  REQUIRE(kept[BandParamId(2, BandField::kDynGroup)] == 3);
  REQUIRE(kept[BandParamId(2, BandField::kDynOn)] == 1);
  // And back: an engine band with no group is off, with its default group
  // and no range.
  EngineParams p;
  p.bands[6].dyn_range = 12.0;
  const ParamValues back = ValuesFromEngineParams(p);
  REQUIRE(back[BandParamId(6, BandField::kDynOn)] == 0);
  REQUIRE(back[BandParamId(6, BandField::kDynGroup)] == 3);
  REQUIRE(back[BandParamId(6, BandField::kDynRange)] == 0.5);
}

TEST_CASE("Preset files save, load and list", "[presets]") {
  const std::filesystem::path dir = TempDir("presets");
  const Preset& factory = FactoryPresets()[2];
  REQUIRE(SavePresetFile(dir / ("b" + std::string(kPresetExtension)), factory));
  REQUIRE(SavePresetFile(dir / ("a" + std::string(kPresetExtension)),
                         FactoryPresets()[1]));
  std::ofstream(dir / "notes.txt") << "not a preset";

  const auto files = ListPresetFiles(dir);
  REQUIRE(files.size() == 2);
  REQUIRE(files[0].filename() == "a" + std::string(kPresetExtension));

  const std::optional<Preset> loaded = LoadPresetFile(files[1]);
  REQUIRE(loaded.has_value());
  REQUIRE(loaded->name == factory.name);
  REQUIRE(PresetToJson(*loaded) == PresetToJson(factory));

  std::string error;
  REQUIRE_FALSE(LoadPresetFile(dir / "notes.txt", &error));
  REQUIRE_FALSE(error.empty());
  REQUIRE_FALSE(ParsePreset(
      R"({"format": "everythingeq-preset", "version": 1,
          "params": {"bands": [{"type": "Bogus"}]}})",
      &error));
}

TEST_CASE("Preset JSON keeps LP and HP slopes", "[presets]") {
  for (const BandType type : {BandType::kLp, BandType::kHp}) {
    for (const FilterSlope slope : {FilterSlope::k12, FilterSlope::k24}) {
      Preset p{"x", {}, {}};
      p.params.bands[0].type = type;
      p.params.bands[0].option = static_cast<int>(slope);
      const std::optional<Preset> back = ParsePreset(PresetToJson(p));
      REQUIRE(back.has_value());
      REQUIRE(back->params.bands[0].type == type);
      REQUIRE(back->params.bands[0].option == static_cast<int>(slope));
    }
  }
}

TEST_CASE("State carries the current preset reference", "[state]") {
  const ParamValues v = RandomValues(7);
  PresetRef ref;
  REQUIRE(DeserializeState(SerializeState(v), &ref));
  REQUIRE(ref.name.empty());

  const std::string s = SerializeState(v, {"My Mix", true});
  const std::optional<ParamValues> back = DeserializeState(s, &ref);
  REQUIRE(back.has_value());
  REQUIRE(*back == v);
  REQUIRE(ref == PresetRef{"My Mix", true});

  // A malformed reference is ignored rather than rejecting the state.
  REQUIRE(DeserializeState(
      R"({"format": "everythingeq-state", "version": 4, "params": {},
          "preset": {"name": 3, "user": "yes"}})",
      &ref));
  REQUIRE(ref.name.empty());
  REQUIRE_FALSE(ref.user);
}

TEST_CASE("Preset names and file names are cleaned up", "[presets]") {
  REQUIRE(CleanPresetName("  Drums / Room\t ") == "Drums  Room");
  REQUIRE(CleanPresetName("\n ") == "");
  REQUIRE(CleanPresetName(std::string(100, 'x')).size() == 64);
  // 63 ASCII bytes then a 2-byte character: not split.
  REQUIRE(CleanPresetName(std::string(63, 'x') + "\xc3\xa9").size() == 63);
  REQUIRE(PresetFileName("a:b?") == "a_b_" + std::string(kPresetExtension));
  REQUIRE(PresetFileName(".hidden") ==
          "_.hidden" + std::string(kPresetExtension));
}

TEST_CASE("Preset library lists, loads, saves and renames", "[presets]") {
  const std::filesystem::path dir = TempDir("library");
  PresetLibrary lib(dir);
  const int nf = static_cast<int>(FactoryPresets().size());
  REQUIRE(lib.num_factory() == nf);
  REQUIRE(static_cast<int>(lib.entries().size()) == nf);
  REQUIRE(lib.Find({FactoryPresets()[3].name, false}) == 3);
  REQUIRE(lib.Find({FactoryPresets()[3].name, true}) == -1);

  // Factory values load as host values.
  const std::optional<ParamValues> f3 = lib.Load(3);
  REQUIRE(f3.has_value());
  REQUIRE(ValuesMatch(*f3, ValuesFromEngineParams(FactoryPresets()[3].params)));

  // Saving a user preset round-trips its values, and user presets sort by
  // name after the factory ones.
  const ParamValues v = RandomValues(11);
  const int zeta = lib.Save("Zeta", v);
  REQUIRE(zeta == nf);
  const int alpha = lib.Save("Alpha", *f3);
  REQUIRE(alpha == nf);
  REQUIRE(lib.Find({"Zeta", true}) == nf + 1);
  const std::optional<ParamValues> back = lib.Load(nf + 1);
  REQUIRE(back.has_value());
  REQUIRE(ValuesMatch(*back, v));
  REQUIRE_FALSE(ValuesMatch(*back, *f3));

  // Saving under an existing name replaces it.
  REQUIRE(lib.Save("Zeta", *f3) == nf + 1);
  REQUIRE(static_cast<int>(lib.entries().size()) == nf + 2);
  REQUIRE(ValuesMatch(*lib.Load(nf + 1), *f3));

  // Rename moves the file; names must be unique among user presets.
  std::string error;
  REQUIRE(lib.Rename(nf + 1, "Alpha", &error) == -1);
  REQUIRE_FALSE(error.empty());
  REQUIRE(lib.Rename(0, "X") == -1);  // Factory.
  const int beta = lib.Rename(nf + 1, "Beta");
  REQUIRE(beta == nf + 1);
  REQUIRE(lib.Ref(beta) == PresetRef{"Beta", true});
  REQUIRE(std::filesystem::exists(dir / PresetFileName("Beta")));
  REQUIRE_FALSE(std::filesystem::exists(dir / PresetFileName("Zeta")));
  // A change of case only keeps the file.
  const int beta2 = lib.Rename(beta, "BETA");
  REQUIRE(beta2 >= nf);
  REQUIRE(lib.Load(beta2).has_value());

  // A fresh library sees the same user presets.
  PresetLibrary again(dir);
  REQUIRE(again.entries().size() == lib.entries().size());
  REQUIRE(again.Find({"Alpha", true}) >= nf);

  REQUIRE_FALSE(lib.Save("  / ", v) >= 0);
}

TEST_CASE("User preset subfolders are menu folders", "[presets]") {
  const std::filesystem::path dir = TempDir("folders");
  {
    PresetLibrary lib(dir);
    REQUIRE(lib.Save("Loose", DefaultParamValues()) >= 0);
  }
  std::filesystem::create_directories(dir / "Drums");
  std::filesystem::create_directories(dir / ".hidden");
  REQUIRE(SavePresetFile(dir / "Drums" / PresetFileName("Kick"),
                         {"Kick", {}, {}}));
  REQUIRE(SavePresetFile(dir / ".hidden" / PresetFileName("Secret"),
                         {"Secret", {}, {}}));
  PresetLibrary lib(dir);
  const int nf = lib.num_factory();
  REQUIRE(lib.entries().size() == static_cast<size_t>(nf + 2));
  // The top folder first, then by folder.
  REQUIRE(lib.entries()[nf].name == "Loose");
  REQUIRE(lib.entries()[nf].category.empty());
  REQUIRE(lib.entries()[nf + 1].name == "Kick");
  REQUIRE(lib.entries()[nf + 1].category == "Drums");
  // Renaming keeps a preset in its folder.
  REQUIRE(lib.Rename(nf + 1, "Kick In") >= 0);
  REQUIRE(std::filesystem::exists(dir / "Drums" / PresetFileName("Kick In")));
  // Factory presets carry their categories.
  REQUIRE(lib.entries()[1].category == FactoryPresets()[1].category);
  REQUIRE_FALSE(lib.entries()[1].category.empty());
}

TEST_CASE("Undo groups gestures and clears redo on new edits", "[undo]") {
  UndoHistory h;
  REQUIRE_FALSE(h.CanUndo());

  h.Record(1, 0.0, 1.0);  // Single step.
  h.BeginGesture();       // A drag: one step, first before / last after.
  h.Record(2, 0.5, 0.6);
  h.Record(2, 0.6, 0.7);
  h.Record(3, 0.0, 1.0);
  h.EndGesture();

  std::vector<ParamChange> c = h.Undo();
  REQUIRE(c.size() == 2);
  REQUIRE(c[0].id == 3);
  REQUIRE(c[0].value == 0.0);
  REQUIRE(c[1].id == 2);
  REQUIRE(c[1].value == 0.5);
  REQUIRE(h.CanRedo());

  c = h.Redo();
  REQUIRE(c.size() == 2);
  REQUIRE(c[0].value == 0.7);

  h.Undo();
  h.Record(4, 0.0, 2.0);  // A new edit clears the redo history.
  REQUIRE_FALSE(h.CanRedo());
  c = h.Undo();
  REQUIRE(c.size() == 1);
  REQUIRE(c[0].id == 4);
  c = h.Undo();
  REQUIRE(c[0].id == 1);
  REQUIRE_FALSE(h.CanUndo());
}

TEST_CASE("Undo closes gestures whose end was lost", "[undo]") {
  UndoHistory h;
  h.BeginGesture();
  h.BeginGesture();
  h.Record(1, 0.0, 1.0);
  h.EndGesture();
  REQUIRE_FALSE(h.CanUndo());
  h.EndAllGestures();
  REQUIRE(h.CanUndo());
  h.Record(2, 0.0, 1.0);  // Outside any gesture: a step of its own.
  REQUIRE(h.Undo().size() == 1);
  REQUIRE(h.Undo().size() == 1);
}

TEST_CASE("Undo ignores no-op edits and is bounded", "[undo]") {
  UndoHistory h(3);
  h.Record(1, 0.5, 0.5);
  h.BeginGesture();
  h.Record(2, 0.1, 0.2);
  h.Record(2, 0.2, 0.1);  // Back where it started.
  h.EndGesture();
  REQUIRE_FALSE(h.CanUndo());
  for (int i = 0; i < 5; ++i) h.Record(i, 0.0, 1.0);
  int steps = 0;
  while (h.CanUndo()) {
    h.Undo();
    ++steps;
  }
  REQUIRE(steps == 3);
}

}  // namespace eeq::test
