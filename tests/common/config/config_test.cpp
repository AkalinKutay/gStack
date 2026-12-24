#include "common/config/config.h"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gstack {
namespace {

class ConfigTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name = testing::TempDir() + "gstack_config_XXXXXX";
    ASSERT_NE(mkdtemp(name.data()), nullptr);
    dir_ = name;
    path_ = dir_ + "/test.yaml";
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  void write(std::string_view yaml) { std::ofstream(path_, std::ios::binary) << yaml; }

  ConfigNode open(std::string_view yaml) {
    write(yaml);
    Result<ConfigNode> root = ConfigNode::load(path_);
    EXPECT_TRUE(root) << root.error().message;
    return std::move(root).value();
  }

  std::string load_error(std::string_view yaml) {
    write(yaml);
    const Result<ConfigNode> root = ConfigNode::load(path_);
    if (root) return "no error";
    EXPECT_EQ(root.error().code, Errc::parse_error);
    return without_path(root.error().message);
  }

  // The message with the known file name removed from every line.
  std::string problems(ConfigNode& root) {
    const Result<void> result = root.finish();
    if (result) return "";
    EXPECT_EQ(result.error().code, Errc::invalid_argument);
    return without_path(result.error().message);
  }

  std::string without_path(const std::string& message) {
    std::string out;
    size_t begin = 0;
    while (begin <= message.size()) {
      const size_t end = std::min(message.find('\n', begin), message.size());
      std::string line = message.substr(begin, end - begin);
      EXPECT_TRUE(line.starts_with(path_ + ":")) << line;
      if (!out.empty()) out += '\n';
      out += line.substr(path_.size() + 1);
      begin = end + 1;
    }
    return out;
  }

  std::string dir_, path_;
};

// The gNB file of platform.md 4.7.
constexpr std::string_view kGnb = R"(host_plan: configs/host/i7-1355u.yaml   # 4.9; zorunlu
realtime: strict                        # strict | relaxed | off
l1_backend: cpu                         # cpu | cuda
ldpc_backend: avx2                      # avx2 | neon
radio:
  config: configs/radio/b206mini.yaml   # sürücü, kazanç, tel biçimi, kalibrasyon
  time: realtime                        # realtime | stepped (3.3)
cell:
  band: 78
  scs_khz: 30
  bandwidth_mhz: 20
  dl_carrier_center_arfcn: 632628       # 3489,42 MHz; TDD'de UL aynı
  gscn: 7839
  coreset0_index: 12
)";

enum class Realtime : uint8_t { strict, relaxed, off };
enum class Ldpc : uint8_t { by_arch, avx2, neon };

struct CellConfig {
  uint16_t band = 0;
  uint8_t scs_khz = 0, coreset0_index = 0;
  uint32_t bandwidth_mhz = 0, dl_carrier_center_arfcn = 0, gscn = 0;
  double tx_gain_db = 60.5;
};

struct GnbConfig {
  std::string host_plan, radio_config, l1_backend = "cpu";
  Realtime realtime = Realtime::strict;
  Ldpc ldpc = Ldpc::by_arch;
  bool stepped = false;
  CellConfig cell;
};

void bind(ConfigNode& c, CellConfig& out) {
  c.required("band", out.band, {1, 1024});
  c.required("scs_khz", out.scs_khz, {30, 30});
  c.required("bandwidth_mhz", out.bandwidth_mhz, {.min = 5, .max = 100});
  c.required("dl_carrier_center_arfcn", out.dl_carrier_center_arfcn, {0, 3'279'165});
  c.required("gscn", out.gscn);
  c.required("coreset0_index", out.coreset0_index, {0, 15});
  c.optional("tx_gain_db", out.tx_gain_db, {0.0, 89.75});
}

void bind(ConfigNode& c, GnbConfig& out) {
  c.required("host_plan", out.host_plan);
  c.choice("realtime", out.realtime,
           {{"strict", Realtime::strict}, {"relaxed", Realtime::relaxed}, {"off", Realtime::off}});
  c.optional("l1_backend", out.l1_backend);
  c.choice("ldpc_backend", out.ldpc, {{"avx2", Ldpc::avx2}, {"neon", Ldpc::neon}});
  ConfigNode radio = c.child("radio");
  radio.required("config", out.radio_config);
  radio.choice("time", out.stepped, {{"realtime", false}, {"stepped", true}});
  ConfigNode cell = c.child("cell");
  bind(cell, out.cell);
}

TEST_F(ConfigTest, ReadsTheDocumentedGnbFile) {
  ConfigNode root = open(kGnb);
  GnbConfig config;
  bind(root, config);
  EXPECT_EQ(problems(root), "");
  EXPECT_EQ(config.host_plan, "configs/host/i7-1355u.yaml");
  EXPECT_EQ(config.realtime, Realtime::strict);
  EXPECT_EQ(config.l1_backend, "cpu");
  EXPECT_EQ(config.ldpc, Ldpc::avx2);
  EXPECT_EQ(config.radio_config, "configs/radio/b206mini.yaml");
  EXPECT_FALSE(config.stepped);
  EXPECT_EQ(config.cell.band, 78);
  EXPECT_EQ(config.cell.scs_khz, 30);
  EXPECT_EQ(config.cell.bandwidth_mhz, 20U);
  EXPECT_EQ(config.cell.dl_carrier_center_arfcn, 632'628U);
  EXPECT_EQ(config.cell.gscn, 7839U);
  EXPECT_EQ(config.cell.coreset0_index, 12);
  EXPECT_EQ(config.cell.tx_gain_db, 60.5);  // default
}

TEST_F(ConfigTest, ReportsEveryProblemWithFileLineAndPath) {
  ConfigNode root = open(R"(realtime: strikt
l1_backend: [cpu]
radio:
  time: stepped
cell:
  band: 0
  scs_khz: 30 kHz
  bandwith_mhz: 20
  dl_carrier_center_arfcn: "632628"
  gscn:
  coreset0_index: 12
celll: {}
)");
  GnbConfig config;
  bind(root, config);
  EXPECT_EQ(problems(root),
            "1: host_plan: required key is missing\n"
            "1: realtime: expected one of: strict, relaxed, off; got 'strikt'\n"
            "2: l1_backend: expected a single value, got a list\n"
            "3: radio.config: required key is missing\n"
            "5: cell.bandwidth_mhz: required key is missing\n"
            "6: cell.band: 0 is out of range; must be from 1 to 1024\n"
            "7: cell.scs_khz: expected an integer, got '30 kHz'\n"
            "8: cell.bandwith_mhz: unknown key; known keys here: band, scs_khz, bandwidth_mhz, "
            "dl_carrier_center_arfcn, gscn, coreset0_index, tx_gain_db\n"
            "9: cell.dl_carrier_center_arfcn: expected an integer, got the quoted text "
            "\"632628\"; remove the quotes\n"
            "10: cell.gscn: the value is empty\n"
            "12: celll: unknown key; known keys here: host_plan, realtime, l1_backend, "
            "ldpc_backend, radio, cell");
  // Bad values leave the output alone, good ones are read.
  EXPECT_EQ(config.realtime, Realtime::strict);
  EXPECT_EQ(config.l1_backend, "cpu");
  EXPECT_TRUE(config.stepped);
  EXPECT_EQ(config.cell.band, 0);
  EXPECT_EQ(config.cell.coreset0_index, 12);
  // Asking again gives the same answer.
  EXPECT_EQ(problems(root), problems(root));
}

TEST_F(ConfigTest, ReadsListsAndListsOfLists) {
  ConfigNode root = open(R"(cpus: [0, 1, 63]
share_priority:
  - [ran-slot, l1-dl]
  - [a]
threads:
  - { name: usb-evt, cpus: [4], external: true }
  - name: ran-cp
    cpus: [8, 9]
    nice: -10
)");
  std::vector<uint32_t> cpus;
  for (auto& n : root.child("cpus").items()) {
    uint32_t cpu = 0;
    n.value(cpu, {0, 63});
    cpus.push_back(cpu);
  }
  EXPECT_EQ(cpus, (std::vector<uint32_t>{0, 1, 63}));

  std::vector<std::vector<std::string>> groups;
  for (auto& group : root.child("share_priority").items()) {
    groups.emplace_back();
    for (auto& n : group.items()) n.value(groups.back().emplace_back());
  }
  EXPECT_EQ(groups, (std::vector<std::vector<std::string>>{{"ran-slot", "l1-dl"}, {"a"}}));

  std::string summary;
  for (auto& thread : root.child("threads").items()) {
    std::string name;
    int nice = 0;
    bool external = false;
    thread.required("name", name);
    thread.optional("nice", nice, {-20, 19});
    thread.optional("external", external);
    summary += name + "/" + std::to_string(nice) + (external ? "/external" : "");
    for (auto& n : thread.child("cpus").items()) {
      uint8_t cpu = 0;
      n.value(cpu);
      summary += " " + std::to_string(cpu);
    }
    summary += "\n";
  }
  EXPECT_EQ(summary, "usb-evt/0/external 4\nran-cp/-10 8 9\n");
  EXPECT_TRUE(root.child("absent").items().empty());
  EXPECT_EQ(problems(root), "");
}

TEST_F(ConfigTest, ReportsProblemsInsideLists) {
  ConfigNode root = open(R"(cpus:
  - 1
  - 64
  - x
  -
threads:
  - name: a
    prio: 1
  - { cpus: [1] }
isolated: 3
)");
  for (auto& n : root.child("cpus").items()) {
    uint32_t cpu = 7;
    n.value(cpu, {0, 63});
    EXPECT_TRUE(cpu == 1 || cpu == 7);
  }
  for (auto& thread : root.child("threads").items()) {
    std::string name;
    thread.required("name", name);
    thread.child("cpus").items();
  }
  EXPECT_TRUE(root.child("isolated").items().empty());
  EXPECT_EQ(problems(root),
            "1: cpus[3]: the value is empty\n"
            "3: cpus[1]: 64 is out of range; must be from 0 to 63\n"
            "4: cpus[2]: expected an integer, got 'x'\n"
            "8: threads[0].prio: unknown key; known keys here: name, cpus\n"
            "9: threads[1].name: required key is missing\n"
            "10: isolated: expected a list, got '3'");
}

template <class T>
struct Read {
  std::optional<T> value;
  std::string error;
};

class ConfigNumberTest : public ConfigTest {
 protected:
  // Bounds, if given, are passed on as a Range.
  template <class T, class... Bounds>
  Read<T> read(std::string_view text, Bounds... bounds) {
    ConfigNode root = open("k: " + std::string(text) + "\n");
    T zero = static_cast<T>(0), one = static_cast<T>(1);
    root.required("k", zero, bounds...);
    root.required("k", one, bounds...);
    std::string error = problems(root);
    if (error.empty()) return {zero, ""};
    EXPECT_EQ(zero, static_cast<T>(0)) << "output changed for " << text;
    EXPECT_EQ(one, static_cast<T>(1)) << "output changed for " << text;
    EXPECT_TRUE(error.starts_with("1: k: ")) << error;
    return {std::nullopt, error.substr(6)};
  }
};

TEST_F(ConfigNumberTest, IntegersCoverTheWholeType) {
  EXPECT_EQ(read<uint8_t>("255").value, 255);
  EXPECT_EQ(read<uint8_t>("65").value, 65);  // a number, not the character 'A'
  EXPECT_EQ(read<int8_t>("-128").value, -128);
  EXPECT_EQ(read<int>("+5").value, 5);
  EXPECT_EQ(read<int>("0").value, 0);
  EXPECT_EQ(read<uint32_t>("0xFFFFFF").value, 0xFFFFFFU);
  EXPECT_EQ(read<int>("-0x10").value, -16);
  EXPECT_EQ(read<int64_t>("9223372036854775807").value, std::numeric_limits<int64_t>::max());
  EXPECT_EQ(read<int64_t>("-9223372036854775808").value, std::numeric_limits<int64_t>::min());
  EXPECT_EQ(read<uint64_t>("18446744073709551615").value, std::numeric_limits<uint64_t>::max());
  EXPECT_EQ(read<long long>("-7").value, -7);
}

TEST_F(ConfigNumberTest, IntegersOutsideTheTypeOrRangeAreRejected) {
  EXPECT_EQ(read<uint8_t>("256").error, "256 is out of range; must be from 0 to 255");
  EXPECT_EQ(read<uint8_t>("-1").error, "-1 is out of range; must be from 0 to 255");
  EXPECT_EQ(read<int8_t>("-129").error, "-129 is out of range; must be from -128 to 127");
  EXPECT_EQ(read<int64_t>("9223372036854775808").error,
            "9223372036854775808 is out of range; must be from -9223372036854775808 to "
            "9223372036854775807");
  EXPECT_EQ(read<int64_t>("-9223372036854775809").value, std::nullopt);
  EXPECT_EQ(read<uint64_t>("18446744073709551616").value, std::nullopt);
  EXPECT_EQ(read<uint64_t>("-18446744073709551615").value, std::nullopt);  // 1 modulo 2^64
  EXPECT_EQ(read<int>("5", Range<int>{5, 9}).value, 5);
  EXPECT_EQ(read<int>("9", Range<int>{5, 9}).value, 9);
  EXPECT_EQ(read<int>("4", Range<int>{5, 9}).error, "4 is out of range; must be from 5 to 9");
  EXPECT_EQ(read<int>("10", Range<int>{5, 9}).error, "10 is out of range; must be from 5 to 9");
  EXPECT_EQ(read<int>("-1", Range<int>{.min = 0}).error,
            "-1 is out of range; must be from 0 to 2147483647");
}

TEST_F(ConfigNumberTest, OtherTextIsNotAnInteger) {
  for (const char* text :
       {"1.5", "1e3", "0x", "0xg", "1_000", "+-5", "-x", "ten", "5 ms", "true"}) {
    EXPECT_EQ(read<int>(text).error, std::string("expected an integer, got '") + text + "'");
  }
  // python3-yaml, which reads the host plan in rt.sh, takes 010 for 8.
  EXPECT_EQ(read<int>("010").error, "a number must not start with 0, got '010'");
  EXPECT_EQ(read<int>("-007").error, "a number must not start with 0, got '-007'");
  EXPECT_EQ(read<int>("08").error, "a number must not start with 0, got '08'");
  EXPECT_EQ(read<int>("09").error, "a number must not start with 0, got '09'");
  EXPECT_EQ(read<double>("09.5").error, "a number must not start with 0, got '09.5'");
  EXPECT_EQ(read<int>("!!str 5").error,
            "expected an integer, got the quoted text \"5\"; remove the quotes");
  EXPECT_EQ(read<int>("{a: 1}").error, "expected a single value, got a section");
}

TEST_F(ConfigNumberTest, RealNumbers) {
  EXPECT_EQ(read<double>("3489.42").value, 3489.42);
  EXPECT_EQ(read<double>("-1.5e-3").value, -1.5e-3);
  EXPECT_EQ(read<double>("+.5").value, 0.5);
  EXPECT_EQ(read<double>("7").value, 7.0);
  EXPECT_EQ(read<double>("0.25").value, 0.25);
  EXPECT_EQ(read<long double>("0.5").value, 0.5L);
  // 0.7f is below 0.7: the comparison has to happen in the type of the limit.
  EXPECT_EQ(read<float>("0.7", Range<float>{0.0F, 0.7F}).value, 0.7F);
  EXPECT_EQ(read<double>("90", Range<double>{0.0, 89.75}).error,
            "90 is out of range; must be from 0 to 89.75");
  EXPECT_EQ(read<double>("-1", Range<double>{.min = 0.0}).error,
            "-1 is out of range; must be at least 0");
  EXPECT_EQ(read<double>("1", Range<double>{.max = 0.5}).error,
            "1 is out of range; must be at most 0.5");
  EXPECT_EQ(read<float>("1e39").error, "1e39 is too large or too close to 0 to be stored");
  EXPECT_EQ(read<double>("1e-400", Range<double>{0.0, 1.0}).error,
            "1e-400 is too large or too close to 0 to be stored");
  for (const char* text : {"inf", ".inf", "nan", ".nan", "-inf", "0x10", "1,5", "+-5", "1.5 dB"}) {
    EXPECT_EQ(read<double>(text).error, std::string("expected a number, got '") + text + "'");
  }
}

TEST_F(ConfigNumberTest, BooleansAreTrueOrFalse) {
  EXPECT_EQ(read<bool>("true").value, true);
  EXPECT_EQ(read<bool>("false").value, false);
  for (const char* text : {"yes", "on", "1", "True"}) {
    EXPECT_EQ(read<bool>(text).error, std::string("expected true or false, got '") + text + "'");
  }
  EXPECT_EQ(read<bool>("\"true\"").error, "expected true or false, got the quoted text \"true\"");
}

TEST_F(ConfigTest, TextIsTakenLiterally) {
  ConfigNode root = open(R"(mnc: 01
mcc: "001"
empty: ""
colon: "a: b # c"
number: 5
null_text: "null"
)");
  std::vector<std::string> values;
  for (const char* key : {"mnc", "mcc", "empty", "colon", "number", "null_text"}) {
    root.required(key, values.emplace_back("unset"));
  }
  EXPECT_EQ(values, (std::vector<std::string>{"01", "001", "", "a: b # c", "5", "null"}));
  EXPECT_EQ(problems(root), "");
}

TEST_F(ConfigTest, HasFindsAKeyWithoutReadingIt) {
  ConfigNode root = open("section: { given: 1, none: }\nempty: []\nscalar: 5\n");
  EXPECT_TRUE(root.has("section"));
  EXPECT_TRUE(root.has("empty"));
  EXPECT_FALSE(root.has("missing"));
  const ConfigNode section = root.child("section");
  EXPECT_TRUE(section.has("given"));
  EXPECT_TRUE(section.has("none"));
  EXPECT_FALSE(section.has("missing"));
  EXPECT_FALSE(root.child("missing").has("given"));
  EXPECT_FALSE(root.child("scalar").has("given"));
  EXPECT_FALSE(root.child("empty").has("given"));
  // The keys that were only asked for are unknown, and those that are missing are no suggestion.
  EXPECT_EQ(problems(root), "1: section.given: unknown key\n1: section.none: unknown key");
}

TEST_F(ConfigTest, EmptySectionsReadAsSectionsWithoutKeys) {
  ConfigNode root = open("a: 1\n\nradio:\n\nb: 2\n");
  int a = 0, b = 0, gain = 7;
  std::string config;
  root.required("a", a);
  root.required("b", b);
  root.child("radio").optional("gain", gain);
  root.child("radio").required("config", config);
  root.child("absent").child("deeper").required("key", config);
  EXPECT_EQ(gain, 7);
  EXPECT_EQ(problems(root),
            "1: absent.deeper.key: required key is missing\n"
            "3: radio.config: required key is missing");

  ConfigNode empty = open("# nothing but a comment\n");
  empty.required("a", a);
  EXPECT_EQ(problems(empty), "1: a: required key is missing");
}

TEST_F(ConfigTest, AWrongSectionIsReportedOnce) {
  ConfigNode root = open("cell: 78\nradio: [1]\n");
  int value = 0;
  ConfigNode cell = root.child("cell");
  cell.required("band", value);
  cell.required("gscn", value);
  cell.optional("other", value);
  EXPECT_TRUE(root.child("radio").child("nested").items().empty());
  EXPECT_EQ(problems(root),
            "1: cell: expected a section with 'key: value' lines, got '78'\n"
            "2: radio: expected a section with 'key: value' lines, got a list");
}

TEST_F(ConfigTest, DuplicateKeysAreReported) {
  ConfigNode root = open("cell:\n  band: 78\n  gscn: 1\n  band: 41\n");
  int band = 0, gscn = 0;
  root.child("cell").required("band", band);
  root.child("cell").required("gscn", gscn);
  EXPECT_EQ(band, 78);
  EXPECT_EQ(problems(root), "4: cell.band: the key is already given on line 2");
}

TEST_F(ConfigTest, ModulesReportTheirOwnRules) {
  ConfigNode root = open("dns:\npool:\n  size: 5\nname: x\n");
  ConfigNode dns = root.child("dns");
  if (dns.items().empty()) dns.fail("needs at least one address");  // one problem per node
  ConfigNode absent = root.child("slices");
  if (absent.items().empty()) absent.fail("needs at least one slice");
  ConfigNode pool = root.child("pool");
  pool.fail("does not contain 10.0.0.1");
  root.child("name").fail("is already taken");
  EXPECT_EQ(problems(root),
            "1: dns: expected a list, got nothing\n"
            "1: slices: needs at least one slice\n"
            "2: pool: does not contain 10.0.0.1\n"
            "3: pool.size: unknown key\n"
            "4: name: is already taken");
}

TEST_F(ConfigTest, AliasesReadLikeTheOriginal) {
  ConfigNode root = open("p: &cores { cpus: 4, khz: 5 }\ne: *cores\nn: &n 7\nm: *n\n");
  int sum = 0;
  for (const char* section : {"p", "e"}) {
    for (const char* key : {"cpus", "khz"}) {
      int value = 0;
      root.child(section).required(key, value);
      sum += value;
    }
  }
  int n = 0, m = 0;
  root.required("n", n);
  root.required("m", m);
  EXPECT_EQ(sum, 18);
  EXPECT_EQ(m, 7);
  EXPECT_EQ(problems(root), "");
}

TEST_F(ConfigTest, NestedAliasesHaveALimit) {
  // Every level stands for ten times the values of the one before: 10^12 in the last line.
  std::string yaml = "l0: &a0 [1, 1, 1, 1, 1, 1, 1, 1, 1, 1]\n";
  for (int level = 1; level < 12; ++level) {
    const std::string alias = "*a" + std::to_string(level - 1);
    yaml += "l" + std::to_string(level) + ": &a" + std::to_string(level) + " [" + alias;
    for (int i = 1; i < 10; ++i) yaml += ", " + alias;
    yaml += "]\n";
  }
  // l0 stands for 11 values, l1 for 111, l2 for 1111; nine l2 make l3 stand for exactly 10 000, the
  // tenth, at column 10 + 9 * 5, is one too many.
  EXPECT_EQ(load_error(yaml),
            "4: YAML error at column 55: too many values: more than 10000, counting what each "
            "alias stands for");

  // The same number written out in many lists.
  std::string lists;
  for (int i = 0; i < 1000; ++i)
    lists += "k" + std::to_string(i) + ": [1, 2, 3, 4, 5, 6, 7, 8, 9]\n";
  EXPECT_EQ(load_error(lists).substr(0, 6), "1000: ");

  std::string fits;
  for (int i = 0; i < 999; ++i) fits += "k" + std::to_string(i) + ": [1, 2, 3, 4, 5, 6, 7, 8, 9]\n";
  ConfigNode root = open(fits);
  EXPECT_EQ(root.child("k998").items().size(), 9U);
}

TEST_F(ConfigTest, AMissingKeyIsReportedOnceForAllReaders) {
  ConfigNode root = open("a: 1\n");
  int a = 0, k = 0;
  root.required("a", a);
  root.required("k", k);
  root.required("k", k);
  EXPECT_EQ(problems(root), "1: k: required key is missing");
}

TEST_F(ConfigTest, LineNumbersSurviveWindowsLineEndsAndByteOrderMark) {
  ConfigNode root = open(
      "\xEF\xBB\xBF"
      "a: \"1\"\r\n# ş\r\nb: x\r\n");
  std::string a;
  int b = 0;
  root.required("a", a);
  root.required("b", b);
  EXPECT_EQ(a, "1");
  EXPECT_EQ(problems(root), "3: b: expected an integer, got 'x'");
}

TEST_F(ConfigTest, SyntaxErrorsNameTheLine) {
  struct Case {
    const char* yaml;
    const char* expected;
  };
  const Case kCases[] = {
      {"a: 1\nb: c: d\n", "2: YAML error at column 5: unexpected ':'"},
      {"a: 1\n  b: 2\n", "2: YAML error at column 4: unexpected ':'"},
      {"a:\n  - 1\n  - [2, 3\n", "3: YAML error at column 5: this bracket is not closed"},
      {"a: {b: 1,\n  c: [2, 3]\nd: 4\n", "1: YAML error at column 4: this bracket is not closed"},
      {"a: 1\nb: @x\n", "2: YAML error at column 4: unknown token"},
      {"a: 1\nb: \"x\nc: 3\n", "2: YAML error at column 4: the closing quote is missing"},
      {"a: 1\nb: 'it''s\nc: 3\n", "2: YAML error at column 4: the closing quote is missing"},
      {"a: \"x\\\"\n", "1: YAML error at column 4: the closing quote is missing"},
      {"\xEF\xBB\xBF"
       "a: 'x\nb: 1\n",
       "1: YAML error at column 4: the closing quote is missing"},
      // Also behind an anchor or a tag.
      {"a: &p \"abc\nb: 1\n", "1: YAML error at column 4: the closing quote is missing"},
      {"a: !!str 'abc\nb: 1\n", "1: YAML error at column 4: the closing quote is missing"},
      {"a: &p !!str \"abc\nb: 1\n", "1: YAML error at column 4: the closing quote is missing"},
      {"a: !!str &p # \"\n  # '\n  'abc\nb: 1\n",
       "1: YAML error at column 4: the closing quote is missing"},
      {"&k \"a: 1\nb: 1\n", "1: YAML error at column 1: the closing quote is missing"},
      {"a: *b\n", "1: YAML error at column 4: the referenced anchor is not defined"},
      {"a: &a [*a]\n",
       "1: YAML error at column 8: the alias needs a complete value given before it"},
      {"? [a, b]\n: 1\n", "1: YAML error at column 3: a key must be plain text"},
      {": 1\n", "1: YAML error at column 1: a key is missing before ':'"},
      {"a: 1\n---\nb: 2\n", "2: YAML error at column 1: the file has a second document"},
      {"a:1\n", "1: expected 'key: value' lines, got a single value"},
      {"- 1\n- 2\n", "1: expected 'key: value' lines, got a list"},
  };
  for (const Case& c : kCases) {
    const std::string error = load_error(c.yaml);
    EXPECT_TRUE(error.starts_with(c.expected)) << c.yaml << "gave " << error;
  }
}

TEST_F(ConfigTest, QuotesThatCloseAreAccepted) {
  ConfigNode root = open(
      "a: &p 'it''s'\nb: !!str &q \"x\\\"y\"\nc: \"two\n  lines\"\nd: ''\ne: &r one \"quote\n");
  std::vector<std::string> values(5);
  root.required("a", values[0]);
  root.required("b", values[1]);
  root.required("c", values[2]);
  root.required("d", values[3]);
  root.required("e", values[4]);
  EXPECT_EQ(values, (std::vector<std::string>{"it's", "x\"y", "two lines", "", "one \"quote"}));
  EXPECT_EQ(problems(root), "");
}

TEST_F(ConfigTest, UnreadableFilesNameThePathAndTheReason) {
  const Result<ConfigNode> missing = ConfigNode::load(dir_ + "/none.yaml");
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::not_found);
  EXPECT_EQ(missing.error().message, dir_ + "/none.yaml: cannot open: No such file or directory");

  const Result<ConfigNode> directory = ConfigNode::load(dir_);
  ASSERT_FALSE(directory);
  EXPECT_EQ(directory.error().code, Errc::io_error);
  EXPECT_EQ(directory.error().message, dir_ + ": cannot read: Is a directory");

  write("a: 1\n");
  ASSERT_EQ(chmod(path_.c_str(), 0), 0);
  const Result<ConfigNode> forbidden = ConfigNode::load(path_);
  if (geteuid() == 0) {
    EXPECT_TRUE(forbidden);  // root reads every file
  } else {
    ASSERT_FALSE(forbidden);
    EXPECT_EQ(forbidden.error().code, Errc::permission_denied);
    EXPECT_EQ(forbidden.error().message, path_ + ": cannot open: Permission denied");
  }
}

using ConfigDeathTest = ConfigTest;

TEST_F(ConfigDeathTest, FinishIsForTheRoot) {
  ConfigNode root = open("a: {}\n");
  ConfigNode a = root.child("a");
  EXPECT_DEATH(static_cast<void>(a.finish()), "root");
}

}  // namespace
}  // namespace gstack
