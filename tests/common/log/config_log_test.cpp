// ConfigNode::secret() and effective(), and what log_config() makes of them.

#include "common/log/config_log.h"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <tuple>
#include <vector>

#include "common/config/config.h"
#include "common/metrics/metrics.h"
#include "common/trace/trace.h"
#include "tests/common/log/support.h"

namespace gstack::log {
namespace {

using Entry = std::tuple<std::string, std::string, bool>;
using Lines = std::vector<std::string>;

constexpr const char* kSecret = "465b5ce8b199b49faa5f0a2ee238a6bc";

class ConfigLogTest : public LogTest {
 protected:
  ConfigNode load(const std::string& yaml) {
    const std::string path = file();
    std::ofstream(path) << yaml;
    Result<ConfigNode> node = ConfigNode::load(path);
    EXPECT_TRUE(node) << node.error().message;
    return std::move(node).value();
  }
  std::string file() const { return (dir_ / "gnb.yaml").string(); }

  static std::vector<Entry> effective(const ConfigNode& root) {
    std::vector<Entry> all;
    for (const ConfigEntry& e : root.effective()) all.emplace_back(e.path, e.value, e.from_file);
    return all;
  }
};

enum class Mode : uint8_t { strict, relaxed, automatic };

TEST_F(ConfigLogTest, EveryKeyThatWasReadInThatOrder) {
  ConfigNode root = load(
      "z_name: \"cell 1\"\n"
      "radio:\n"
      "  gain_db: +30.5\n"
      "  mask: 0x1F\n"
      "mode: relaxed\n"
      "cpus: [3, 5]\n"
      "threads:\n"
      "  - { name: rx, priority: 90 }\n"
      "  - { name: tx }\n"
      "on: true\n");
  ConfigNode radio = root.child("radio");
  std::string name = "unnamed";
  double gain = 0;
  float loss = 0.1F;
  uint8_t mask = 0;
  int8_t offset = -7;
  bool on = false;
  bool off = false;
  Mode mode = Mode::strict;
  Mode other = Mode::strict;
  Mode backend = Mode::automatic;
  radio.required("gain_db", gain, {0, 76});
  radio.optional("mask", mask);
  radio.optional("offset", offset, {-10, 10});
  radio.optional("loss_db", loss);
  root.optional("z_name", name);
  root.optional("on", on);
  root.child("missing").optional("off", off);
  root.choice("mode", mode, {{"strict", Mode::strict}, {"relaxed", Mode::relaxed}});
  root.choice("other", other, {{"strict", Mode::strict}, {"relaxed", Mode::relaxed}});
  root.choice("backend", backend, {{"strict", Mode::strict}, {"relaxed", Mode::relaxed}});
  for (ConfigNode& cpu : root.child("cpus").items()) {
    uint32_t value = 0;
    cpu.value(value, {0, 63});
  }
  for (ConfigNode& thread : root.child("threads").items()) {
    std::string thread_name;
    int priority = 0;
    thread.required("name", thread_name);
    thread.optional("priority", priority);
  }
  // A second module that reads a key does not repeat it.
  radio.required("gain_db", gain);
  std::string absent = "second default";
  root.child("missing").optional("off", absent);

  ASSERT_TRUE(root.finish());
  EXPECT_EQ(effective(root), (std::vector<Entry>{
                                 {"radio.gain_db", "30.5", true},
                                 {"radio.mask", "31", true},
                                 {"radio.offset", "-7", false},
                                 {"radio.loss_db", "0.1", false},
                                 {"z_name", "cell 1", true},
                                 {"on", "true", true},
                                 {"missing.off", "false", false},
                                 {"mode", "relaxed", true},
                                 {"other", "strict", false},
                                 {"backend", "unset", false},
                                 {"cpus[0]", "3", true},
                                 {"cpus[1]", "5", true},
                                 {"threads[0].name", "rx", true},
                                 {"threads[0].priority", "90", true},
                                 {"threads[1].name", "tx", true},
                                 {"threads[1].priority", "0", false},
                             }));
}

TEST_F(ConfigLogTest, SecretValuesAreHidden) {
  ConfigNode root = load("db: { key: " + std::string(kSecret) + ", key_file: /etc/gstack/key }\n" +
                         "keys:\n  - k: " + kSecret + "\n  - k: " + kSecret + "\nplain: 5\n");
  ConfigNode db = root.child("db");
  std::string key;
  std::string file;
  std::string absent = kSecret;
  int plain = 0;
  db.secret("key");
  root.secret("keys");  // with everything below
  root.secret("absent");
  db.required("key", key);
  db.required("key_file", file);
  for (ConfigNode& item : root.child("keys").items()) {
    std::string k;
    item.required("k", k);
    EXPECT_EQ(k, kSecret);
  }
  root.optional("absent", absent);
  root.optional("plain", plain);
  EXPECT_EQ(key, kSecret);
  ASSERT_TRUE(root.finish());
  EXPECT_EQ(effective(root), (std::vector<Entry>{
                                 {"db.key", "***", true},
                                 {"db.key_file", "/etc/gstack/key", true},
                                 {"keys[0].k", "***", true},
                                 {"keys[1].k", "***", true},
                                 {"absent", "***", false},
                                 {"plain", "5", true},
                             }));
}

// Every message that quotes the value of a key.
TEST_F(ConfigLogTest, ProblemsDoNotShowSecretValues) {
  ConfigNode root = load(
      "a_integer: s3cr3t\n"
      "b_quoted: \"4711\"\n"
      "c_zero: 04711\n"
      "d_range: 4711\n"
      "e_real: s3cr3t\n"
      "f_real_range: 4711.5\n"
      "g_real_size: 4711e999999\n"
      "h_bool: s3cr3t\n"
      "i_choice: s3cr3t\n"
      "j_section: s3cr3t\n"
      "k_reason: s3cr3t\n"
      "l_list: s3cr3t\n");
  for (const char* key : {"a_integer", "b_quoted", "c_zero", "d_range", "e_real", "f_real_range",
                          "g_real_size", "h_bool", "i_choice", "j_section", "k_reason", "l_list"}) {
    root.secret(key);
  }
  int n = 0;
  double x = 0;
  bool b = false;
  Mode mode = Mode::strict;
  std::string text;
  root.required("a_integer", n);
  root.required("b_quoted", n);
  root.required("c_zero", n);
  root.required("d_range", n, {0, 9});
  root.required("e_real", x);
  root.required("f_real_range", x, {0, 9});
  root.required("g_real_size", x);
  root.required("h_bool", b);
  root.choice("i_choice", mode, {{"strict", Mode::strict}});
  root.child("j_section").required("key", n);
  root.required("k_reason", text);
  root.child("k_reason").fail("key s3cr3t is too short: s3cr3t");
  EXPECT_TRUE(root.child("l_list").items().empty());

  const Result<void> r = root.finish();
  ASSERT_FALSE(r);
  const std::string at = file() + ":";
  EXPECT_EQ(
      r.error().message,
      at + "1: a_integer: expected an integer, got '***'\n" + at +
          "2: b_quoted: expected an integer, got the quoted text \"***\"; remove the quotes\n" +
          at + "3: c_zero: a number must not start with 0, got '***'\n" + at +
          "4: d_range: *** is out of range; must be from 0 to 9\n" + at +
          "5: e_real: expected a number, got '***'\n" + at +
          "6: f_real_range: *** is out of range; must be from 0 to 9\n" + at +
          "7: g_real_size: *** is too large or too close to 0 to be stored\n" + at +
          "8: h_bool: expected true or false, got '***'\n" + at +
          "9: i_choice: expected one of: strict; got '***'\n" + at +
          "10: j_section: expected a section with 'key: value' lines, got '***'\n" + at +
          "11: k_reason: key *** is too short: ***\n" + at +
          "12: l_list: expected a list, got '***'");
}

// The value as the module knows it: 0x1F2E was read as 7982.
TEST_F(ConfigLogTest, ConvertedSecretIsHiddenInAReason) {
  ConfigNode root = load("k: 0x1F2E\n");
  root.secret("k");
  uint32_t k = 0;
  root.required("k", k);
  root.child("k").fail("0x1F2E is weak, " + std::to_string(k) + " as well");
  const Result<void> r = root.finish();
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().message, file() + ":1: k: *** is weak, *** as well");
}

// A key file that is given instead of the configuration.
TEST_F(ConfigLogTest, FileWithOneValueIsNotQuoted) {
  std::ofstream(file()) << kSecret << "\n";
  const Result<ConfigNode> r = ConfigNode::load(file());
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().message, file() + ":1: expected 'key: value' lines, got a single value");
}

// --- The sections of log, metrics and trace ----------------------------------------------------

TEST_F(ConfigLogTest, DefaultsOfTheSections) {
  ConfigNode root = load("cell: 1\n");
  int cell = 0;
  root.required("cell", cell);
  Config log_settings;
  metrics::Config metrics_config;
  trace::Config trace_config;
  ConfigNode node = root.child("log");
  bind(node, log_settings);
  node = root.child("metrics");
  bind(node, metrics_config);
  node = root.child("trace");
  bind(node, trace_config);
  ASSERT_TRUE(root.finish());
  // The table in platform.md 4.7.
  std::vector<Entry> expected = {{"cell", "1", true},
                                 {"log.path", "", false},
                                 {"log.console", "true", false},
                                 {"log.rotate_mib", "64", false},
                                 {"log.keep_files", "8", false},
                                 {"log.level", "info", false}};
  for (const char* module :
       {"common", "radio", "phy", "mac", "rlc", "pdcp", "rrc", "ngap", "gnb", "core"}) {
    expected.emplace_back(std::string("log.levels.") + module, "info", false);
  }
  const std::vector<Entry> others = {
      {"metrics.jsonl_path", "", false},         {"metrics.socket_path", "", false},
      {"metrics.period_ms", "1000", false},      {"trace.dir", "", false},
      {"trace.ring_mib", "16", false},           {"trace.dump_ms", "200", false},
      {"trace.min_dump_interval_s", "10", false}};
  expected.insert(expected.end(), others.begin(), others.end());
  EXPECT_EQ(effective(root), expected);
  EXPECT_EQ(log_settings.rotate_bytes, 67'108'864U);
}

TEST_F(ConfigLogTest, EveryKeyOfTheSections) {
  ConfigNode root = load(
      "log: { path: /var/log/gnb.log, console: false, rotate_mib: 2, keep_files: 3, level: warn,\n"
      "       levels: { common: trace, radio: debug, phy: info, mac: error, rlc: fatal, rrc: "
      "info,\n"
      "                 ngap: debug, gnb: trace, core: error } }\n"
      "metrics: { jsonl_path: /run/m.jsonl, socket_path: /run/m.sock, period_ms: 250 }\n"
      "trace: { dir: /var/trace, ring_mib: 4, dump_ms: 300, min_dump_interval_s: 0 }\n");
  Config c;
  metrics::Config m;
  trace::Config t;
  ConfigNode node = root.child("log");
  bind(node, c);
  node = root.child("metrics");
  bind(node, m);
  node = root.child("trace");
  bind(node, t);
  const Result<void> r = root.finish();
  ASSERT_TRUE(r) << r.error().message;
  EXPECT_EQ(c.path, "/var/log/gnb.log");
  EXPECT_FALSE(c.console);
  EXPECT_EQ(c.rotate_bytes, 2'097'152U);
  EXPECT_EQ(c.keep_files, 3U);
  // In the order of Module; pdcp has the level of all.
  EXPECT_EQ(c.levels,
            (std::array{Level::trace, Level::debug, Level::info, Level::error, Level::fatal,
                        Level::warn, Level::info, Level::debug, Level::trace, Level::error}));
  EXPECT_EQ(m.jsonl_path, "/run/m.jsonl");
  EXPECT_EQ(m.socket_path, "/run/m.sock");
  EXPECT_EQ(m.period_ms, 250U);
  EXPECT_EQ(t.dir, "/var/trace");
  EXPECT_EQ(t.ring_mib, 4U);
  EXPECT_EQ(t.dump_ms, 300U);
  EXPECT_EQ(t.min_dump_interval_s, 0U);
}

TEST_F(ConfigLogTest, WrongValuesInTheSections) {
  ConfigNode root = load(
      "log:\n"
      "  level: loud\n"
      "  levels: { l1: debug }\n"
      "metrics: { period_ms: 0 }\n"
      "trace: { ring_mib: 1025 }\n");
  Config c;
  metrics::Config m;
  trace::Config t;
  ConfigNode node = root.child("log");
  bind(node, c);
  node = root.child("metrics");
  bind(node, m);
  node = root.child("trace");
  bind(node, t);
  const Result<void> r = root.finish();
  ASSERT_FALSE(r);
  const std::string at = file() + ":";
  EXPECT_EQ(
      r.error().message,
      at + "2: log.level: expected one of: trace, debug, info, warn, error, fatal; got 'loud'\n" +
          at +
          "3: log.levels.l1: unknown key; known keys here: common, radio, phy, mac, rlc, "
          "pdcp, rrc, ngap, gnb, core\n" +
          at + "4: metrics.period_ms: 0 is out of range; must be from 1 to 3600000\n" + at +
          "5: trace.ring_mib: 1025 is out of range; must be from 1 to 1024");
}

TEST_F(ConfigLogTest, EffectiveNeedsAValidFile) {
  ConfigNode root = load("a: 1\n");
  EXPECT_DEATH(static_cast<void>(root.effective()), "finished");
  EXPECT_FALSE(root.finish());  // nobody read a
  EXPECT_DEATH(static_cast<void>(root.effective()), "finished");
}

TEST_F(ConfigLogTest, OneLinePerKey) {
  const std::string path = "/etc/gstack/" + std::string(300, 'p');  // longer than a log record
  ConfigNode root = load("host_plan: " + path + "\nk: " + kSecret + "\nnote: \"a\\nb\"\n");
  root.secret("k");
  std::string plan;
  std::string key;
  std::string note;
  uint32_t period = 1000;
  root.required("host_plan", plan);
  root.required("k", key);
  root.required("note", note);
  root.optional("period_ms", period);
  ASSERT_TRUE(root.finish());

  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(gnb, info, "before");
  log_config("gnb.yaml", root.effective());
  GSTACK_LOG(gnb, info, "after");
  const std::string prefix = "[slot -] [COMMON] [I] config gnb.yaml key=";
  EXPECT_EQ(finish(),
            (Lines{"[slot -] [GNB] [I] before", prefix + "host_plan value=" + path + " source=file",
                   prefix + "k value=*** source=file", prefix + "note value=a\\x0ab source=file",
                   prefix + "period_ms value=1000 source=default", "[slot -] [GNB] [I] after"}));
}

// More keys than a ring has records.
TEST_F(ConfigLogTest, NothingIsDroppedInALongFile) {
  std::string yaml = "values:\n";
  for (int i = 0; i < 5000; ++i) yaml += "  - " + std::to_string(i) + "\n";
  ConfigNode root = load(yaml);
  for (ConfigNode& item : root.child("values").items()) {
    int value = 0;
    item.value(value);
  }
  ASSERT_TRUE(root.finish());
  ASSERT_TRUE(init(config_, named("log")));
  log_config("long.yaml", root.effective());
  const Lines lines = finish();
  ASSERT_EQ(lines.size(), 5000U);
  for (size_t i = 0; i < lines.size(); ++i) {
    ASSERT_EQ(lines[i],
              fmt::format("[slot -] [COMMON] [I] config long.yaml key=values[{0}] value={0} "
                          "source=file",
                          i));
  }
}

TEST_F(ConfigLogTest, FollowsTheLevelOfItsModule) {
  config_.levels.fill(Level::warn);
  ASSERT_TRUE(init(config_, named("log")));
  const std::vector<ConfigEntry> entries = {{"a", "1", true}};
  log_config("gnb.yaml", entries);
  EXPECT_TRUE(finish().empty());
}

}  // namespace
}  // namespace gstack::log
