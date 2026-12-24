#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ran/rrc/cell/gnb_config.h"
#include "ran/rrc/cell/paging.h"

namespace gstack::ran::rrc::test {
namespace {

constexpr std::array<uint16_t, 2> kBandwidthsMhz{20, 40};

std::string read_file(const std::string& name) {
  std::ifstream in(std::string(GSTACK_CONFIGS_DIR) + "/gnb/" + name);
  std::stringstream text;
  text << in.rdbuf();
  if (text.str().empty()) throw std::runtime_error(name + ": missing or empty");
  return text.str();
}

struct Loaded {
  GnbConfig config;
  Result<void> result;
  std::vector<ConfigEntry> effective;  // only if the result is good
};
// The keys of src/gnb are read here only to find those that nobody would read.
Loaded load(const std::string& text) {
  std::string path = testing::TempDir() + "gstack_gnb_XXXXXX";
  const int file = mkstemp(path.data());
  if (file < 0 || write(file, text.data(), text.size()) != std::ssize(text)) {
    throw std::runtime_error("no temporary file");
  }
  close(file);
  Loaded loaded{{}, {}, {}};
  Result<ConfigNode> root = ConfigNode::load(path);
  std::remove(path.c_str());
  if (!root) throw std::runtime_error(root.error().message);
  bind(root.value(), loaded.config);
  std::string value;
  for (const char* key : {"host_plan", "realtime", "l1_backend"}) root.value().required(key, value);
  ConfigNode radio = root.value().child("radio");
  for (const char* key : {"config", "time"}) radio.required(key, value);
  loaded.result = root.value().finish();
  if (loaded.result) {
    for (ConfigEntry& entry : root.value().effective()) loaded.effective.push_back(entry);
  }
  return loaded;
}

// Replaces the first `from`; the test is wrong if there is none.
std::string with(std::string text, const std::string& from, const std::string& to) {
  const size_t at = text.find(from);
  if (at == std::string::npos) throw std::runtime_error("not in the file: " + from);
  return text.replace(at, from.size(), to);
}
ConfigEntry shown(const Loaded& loaded, const std::string& path) {
  for (const ConfigEntry& entry : loaded.effective) {
    if (entry.path == path) return entry;
  }
  throw std::runtime_error("not in the effective configuration: " + path);
}
void expect_problem(const std::string& text, const std::string& problem) {
  const Loaded loaded = load(text);
  ASSERT_FALSE(loaded.result) << "accepted, expected: " << problem;
  EXPECT_NE(loaded.result.error().message.find(problem), std::string::npos)
      << loaded.result.error().message;
}

// --- Files of configs/gnb ---------------------------------------------------------------------

TEST(GnbConfigFiles, CellOf6_1) {
  for (const uint16_t mhz : kBandwidthsMhz) {
    const Loaded loaded = load(read_file("n78_" + std::to_string(mhz) + "mhz.yaml"));
    ASSERT_TRUE(loaded.result) << loaded.result.error().message;
    const CellConfig& cell = loaded.config.cell;
    const phy::ConfigRequest& phy = cell.phy;
    EXPECT_EQ(phy.dl_carrier_center_arfcn, 632628U);
    EXPECT_EQ(phy.ul_carrier_center_arfcn, 632628U);
    EXPECT_EQ(phy.dl_point_a_arfcn, mhz == 20 ? 632016U : 631356U);
    EXPECT_EQ(phy.ul_point_a_arfcn, phy.dl_point_a_arfcn);
    EXPECT_EQ(phy.ssb_arfcn, 632640U);
    EXPECT_EQ(phy.carrier_n_rb, mhz == 20 ? 51 : 106);
    EXPECT_EQ(phy.fft_size, mhz == 20 ? 768 : 1536);
    EXPECT_EQ(phy.sample_rate_hz, mhz == 20 ? 23'040'000U : 46'080'000U);
    EXPECT_EQ(phy.ssb.offset_to_point_a, mhz == 20 ? 32 : 86);
    EXPECT_EQ(phy.ssb.k_ssb, mhz == 20 ? 0 : 12);
    EXPECT_EQ(cell.coreset0_index, 12);
    EXPECT_EQ(cell.coreset0_n_rb, 48);
    EXPECT_EQ(cell.coreset0_start_rb, mhz == 20 ? 0 : 27);
    EXPECT_EQ(cell.ss_pbch_block_power_dbm, mhz == 20 ? -28 : -31);
    EXPECT_EQ(cell.nr_cell_identity, uint64_t{1} << 14 | 1);
    EXPECT_EQ(cell.plmn.mcc, 1);
    EXPECT_EQ(cell.plmn.mnc, 1);
    EXPECT_EQ(cell.plmn.mnc_digits, 2);
    EXPECT_EQ(cell.si_modification_period_frames, 256);
    EXPECT_FALSE(loaded.config.si.sib2);

    const NgapConfig& ngap = loaded.config.ngap;
    EXPECT_EQ(ngap.local_address.len, 4);
    EXPECT_EQ(ngap.local_address.bytes, (std::array<uint8_t, 16>{127, 0, 0, 2}));
    EXPECT_EQ(ngap.amf_address.bytes, (std::array<uint8_t, 16>{127, 0, 0, 1}));
    EXPECT_EQ(ngap.amf_port, 38412);
    EXPECT_EQ(ngap.gnb_id, 1U);
    EXPECT_EQ(ngap.gnb_id_bits, 22);
    EXPECT_EQ(ngap.ran_node_name, "gstack-gnb");
    EXPECT_EQ(loaded.config.n3.local_address.bytes, (std::array<uint8_t, 16>{127, 0, 0, 2}));

    EXPECT_TRUE(loaded.config.mac.ul_proactive_grant);
    EXPECT_EQ(loaded.config.mac.ul_max_cb_per_slot, 14);
    EXPECT_EQ(loaded.config.mac.rlf_dtx_count, 100);
    const RrcConfig& rrc = loaded.config.rrc;
    EXPECT_EQ(rrc.inactivity_timer_ms, 10000U);
    ASSERT_EQ(rrc.cipher_order.size(), 3U);
    EXPECT_EQ(rrc.cipher_order[0], NeaId::Nea2);
    EXPECT_EQ(rrc.cipher_order[2], NeaId::Nea0);
    ASSERT_EQ(rrc.integrity_order.size(), 2U);
    EXPECT_EQ(rrc.integrity_order[0], NiaId::Nia2);
  }
}

// phy.md 2.4 and TS 38.214 V17.16.0 5.1.6.1.1; no CSI-RS in a slot or symbol with something else
TEST(GnbConfigFiles, CsiRsOfTheCell) {
  const CellConfig cell = load(read_file("n78_40mhz.yaml")).config.cell;
  const auto& all = cell.phy.periodic_csi_rs;
  ASSERT_EQ(cell.trs_count, 4);
  ASSERT_EQ(all.size(), 6U);
  std::map<uint16_t, std::vector<uint8_t>> trs_symbols;
  for (size_t i = 0; i < all.size(); ++i) {
    EXPECT_EQ(all[i].period_slots, 40);
    EXPECT_EQ(all[i].pdu.start_crb, 0);
    EXPECT_EQ(all[i].pdu.n_rb, 106);
    EXPECT_EQ(all[i].pdu.scrambling_id, 1);
    const uint16_t slot = all[i].offset_slots % 10;
    EXPECT_LT(slot, 7) << "not a whole DL slot";
    for (const int used : {0, 1, 4, 13, 16}) EXPECT_NE(all[i].offset_slots % 20, used);
    for (const int dmrs : {2, 7, 11}) EXPECT_NE(all[i].pdu.l0, dmrs);
    if (i < 4) {
      EXPECT_EQ(all[i].pdu.type, phy::kCsiRsTracking);
      EXPECT_EQ(all[i].pdu.row, 1);
      EXPECT_EQ(all[i].pdu.density, phy::kDensityThree);
      trs_symbols[all[i].offset_slots].push_back(all[i].pdu.l0);
    }
  }
  ASSERT_EQ(trs_symbols.size(), 2U);
  EXPECT_EQ(trs_symbols.begin()->first + 1, trs_symbols.rbegin()->first);
  for (const auto& [slot, symbols] : trs_symbols) {
    EXPECT_TRUE(symbols == (std::vector<uint8_t>{4, 8}) ||
                symbols == (std::vector<uint8_t>{5, 9}) ||
                symbols == (std::vector<uint8_t>{6, 10}));
  }
  EXPECT_EQ(all[4].pdu.type, phy::kCsiRsNonZeroPower);
  EXPECT_EQ(all[4].pdu.row, 2);
  EXPECT_EQ(all[5].pdu.type, phy::kCsiRsZeroPower);
  // Subcarrier 0 against 4 * f ... 4 * f + 3 with f = 1
  EXPECT_EQ(all[4].pdu.freq_bitmap, 1);
  EXPECT_EQ(all[5].pdu.freq_bitmap, 2);
}

// What only L1 and MAC get: no message shows a wrong value.
TEST(GnbConfigFiles, PhyValuesWithoutAnRrcField) {
  for (const uint16_t mhz : kBandwidthsMhz) {
    const phy::ConfigRequest phy =
        load(read_file("n78_" + std::to_string(mhz) + "mhz.yaml")).config.cell.phy;
    // TS 38.211 V17.11.0 Table 6.3.3.2-3, configuration index 100
    EXPECT_EQ(phy.prach.config_index, 100);
    EXPECT_EQ(phy.prach.format, phy::kPrachFormatA2);
    EXPECT_EQ(phy.prach.scs_mu, 1);
    EXPECT_EQ(phy.scs_mu, 1);
    EXPECT_EQ(phy.n_tx, 1);
    EXPECT_EQ(phy.n_rx, 1);
    EXPECT_EQ(phy.dl_lead_slots, 2);        // phy.md 6.2
    EXPECT_EQ(phy.dl_rms_dbfs, -14);        // phy.md 2.5
    EXPECT_EQ(phy.ul_harq_processes, 16);   // ran-protocols.md 2.3
    EXPECT_EQ(phy.ldpc_max_iterations, 8);  // phy.md 4.1
    EXPECT_EQ(phy.max_ue, 32);
  }
}

// --- Optional keys ----------------------------------------------------------------------------

// Every key without a default, and nothing else
constexpr std::string_view kRequiredKeys = R"(host_plan: file
realtime: off
l1_backend: cpu
radio: { config: file, time: stepped }
cell:
  band: 78
  scs_khz: 30
  bandwidth_mhz: 40
  dl_carrier_center_arfcn: 632628
  phys_cell_id: 1
  plmn: { mcc: "001", mnc: "01" }
  tac: 1
  cell_id: 1
  tx_power_dbm: 0
ngap:
  local_address: 127.0.0.3
  amf_address: 127.0.0.1
  gnb_id: 1
)";

// The file with one more key; path: "section.key" or "section.key.key".
std::string with_key(const std::string& path, const std::string& value) {
  const size_t first = path.find('.');
  const std::string section = path.substr(0, first) + ":\n";
  std::string line = path.substr(first + 1);
  const size_t second = line.find('.');
  line = second == std::string::npos ? "  " + line + ": " + value + "\n"
                                     : "  " + line.substr(0, second) + ": { " +
                                           line.substr(second + 1) + ": " + value + " }\n";
  std::string text(kRequiredKeys);
  if (text.find("\n" + section) == std::string::npos) return text + section + line;
  return with(text, "\n" + section, "\n" + section + line);
}

// Algorithms by preference: Nea2, Nea1, Nea0 are 210.
template <class List>
double digits_of(const List& order) {
  int digits = 0;
  for (const auto algorithm : order) digits = 10 * digits + static_cast<int>(algorithm);
  return digits;
}

struct OptionalKey {
  const char* path;
  const char* default_text;  // platform.md 4.7
  double default_value;      // where the key ends up
  const char* text;
  double value;
  double (*target)(const GnbConfig&);
};
const std::vector<OptionalKey>& optional_keys() {
  using C = const GnbConfig&;
  static const std::vector<OptionalKey> keys = {
      // SSB of 7839 at 632640 and of 7845 at 633216, both with CORESET 0 of index 12 (phy.md 1.3)
      {"cell.gscn", "7839", 632640, "7845", 633216,
       [](C c) -> double { return c.cell.phy.ssb_arfcn; }},
      {"cell.coreset0_index", "12", 12, "11", 11,
       [](C c) -> double { return c.cell.coreset0_index; }},
      {"cell.max_ue", "32", 32, "8", 8, [](C c) -> double { return c.cell.phy.max_ue; }},
      {"cell.prach_root_sequence_index", "1", 1, "45", 45,
       [](C c) -> double { return c.cell.phy.prach.root_sequence_index; }},
      {"cell.dl_rms_dbfs", "-14", -14, "-12.5", -12.5,
       [](C c) { return static_cast<double>(c.cell.phy.dl_rms_dbfs); }},
      {"cell.preamble_target_power_dbm", "-104", -104, "-90", -90,
       [](C c) -> double { return c.cell.preamble_target_power_dbm; }},
      {"cell.p0_nominal_pusch_dbm", "-96", -96, "-80", -80,
       [](C c) -> double { return c.cell.p0_nominal_pusch_dbm; }},
      {"cell.p0_nominal_pucch_dbm", "-100", -100, "-84", -84,
       [](C c) -> double { return c.cell.p0_nominal_pucch_dbm; }},
      {"cell.q_rx_lev_min_dbm", "-130", -130, "-110", -110,
       [](C c) -> double { return c.cell.q_rx_lev_min_dbm; }},
      {"cell.default_paging_cycle_frames", "128", 128, "64", 64,
       [](C c) -> double { return c.cell.default_paging_cycle_frames; }},
      {"cell.ims_emergency_support", "false", 0, "true", 1,
       [](C c) -> double { return c.cell.ims_emergency_support ? 1 : 0; }},
      {"cell.sib2.enabled", "false", 0, "true", 1, [](C c) -> double { return c.si.sib2 ? 1 : 0; }},
      {"cell.sib2.period_frames", "32", 32, "64", 64,
       [](C c) -> double { return c.si.period_frames; }},
      {"cell.sib2.window_slots", "20", 20, "40", 40,
       [](C c) -> double { return c.si.window_slots; }},
      {"cell.ul_max_cb_per_slot", "14", 14, "20", 20,
       [](C c) -> double { return c.mac.ul_max_cb_per_slot; }},
      {"mac.ul_proactive_grant", "true", 1, "false", 0,
       [](C c) -> double { return c.mac.ul_proactive_grant ? 1 : 0; }},
      {"mac.rlf_dtx_count", "100", 100, "200", 200,
       [](C c) -> double { return c.mac.rlf_dtx_count; }},
      {"mac.pf_time_constant_ms", "100", 100, "300", 300,
       [](C c) -> double { return c.mac.pf_time_constant_ms; }},
      {"mac.olla_step_db", "0.5", 0.5, "0.25", 0.25,
       [](C c) { return static_cast<double>(c.mac.olla_step_db); }},
      {"mac.olla_target_bler", "0.1", static_cast<double>(0.1F), "0.125", 0.125,
       [](C c) { return static_cast<double>(c.mac.olla_target_bler); }},
      {"rrc.inactivity_timer_ms", "10000", 10000, "20000", 20000,
       [](C c) -> double { return c.rrc.inactivity_timer_ms; }},
      {"rrc.procedure_guard_ms", "1000", 1000, "2000", 2000,
       [](C c) -> double { return c.rrc.procedure_guard_ms; }},
      {"rrc.gbr_load_limit", "0.7", static_cast<double>(0.7F), "0.5", 0.5,
       [](C c) { return static_cast<double>(c.rrc.gbr_load_limit); }},
      {"ngap.amf_port", "38412", 38412, "5000", 5000,
       [](C c) -> double { return c.ngap.amf_port; }},
      {"ngap.gnb_id_bits", "22", 22, "24", 24, [](C c) -> double { return c.ngap.gnb_id_bits; }},
      // The last octet of the address
      {"n3.address", "127.0.0.2", 2, "127.0.0.9", 9,
       [](C c) -> double { return c.n3.local_address.bytes[3]; }},
      {"ngap.ran_node_name", "gstack-gnb", 10, "a-name", 6,
       [](C c) { return static_cast<double>(c.ngap.ran_node_name.size()); }},
      {"cell.slices", "[{sst: 1}]", 1, "[{ sst: 3 }]", 3,
       [](C c) -> double { return c.cell.slices[0].sst; }},
      // The names in order, as digits
      {"security.ciphering_order", "[NEA2, NEA1, NEA0]", 210, "[NEA0, NEA2, NEA1]", 21,
       [](C c) { return digits_of(c.rrc.cipher_order); }},
      {"security.integrity_order", "[NIA2, NIA1]", 21, "[NIA1, NIA2]", 12,
       [](C c) { return digits_of(c.rrc.integrity_order); }},
  };
  return keys;
}

// Each default, in its place and as the start of the process logs it
TEST(GnbConfigKeys, Defaults) {
  const Loaded loaded = load(std::string(kRequiredKeys));
  ASSERT_TRUE(loaded.result) << loaded.result.error().message;
  for (const OptionalKey& key : optional_keys()) {
    EXPECT_EQ(key.target(loaded.config), key.default_value) << key.path;
    const ConfigEntry entry = shown(loaded, key.path);
    EXPECT_EQ(entry.value, key.default_text) << key.path;
    EXPECT_FALSE(entry.from_file) << key.path;
  }
  // No optional key is missing in the table.
  for (const ConfigEntry& entry : loaded.effective) {
    const auto& keys = optional_keys();
    EXPECT_TRUE(entry.from_file ||
                std::any_of(keys.begin(), keys.end(),
                            [&](const auto& key) { return entry.path == key.path; }))
        << entry.path;
  }
}

// Another value of a key arrives in its place, and nowhere else.
TEST(GnbConfigKeys, OtherValues) {
  for (const OptionalKey& given : optional_keys()) {
    const Loaded loaded = load(with_key(given.path, given.text));
    ASSERT_TRUE(loaded.result) << loaded.result.error().message;
    for (const OptionalKey& key : optional_keys()) {
      EXPECT_EQ(key.target(loaded.config), &key == &given ? given.value : key.default_value)
          << key.path << " with " << given.path;
    }
  }
}

// phy.md 2.5: 3.5 % of EVM for 256QAM, reached by the clipping above and by 12 bits below
TEST(GnbConfigKeys, LimitsOfTheLevel) {
  const auto accepted = [](const char* level) {
    return static_cast<bool>(load(with_key("cell.dl_rms_dbfs", level)).result);
  };
  EXPECT_TRUE(accepted("-6"));
  EXPECT_TRUE(accepted("-44"));
  EXPECT_FALSE(accepted("-5.5"));
  EXPECT_FALSE(accepted("-45"));
}

// --- Rules ------------------------------------------------------------------------------------

TEST(GnbConfigRules, GscnAndCoreset0StopTheStart) {
  const std::string file = read_file("n78_20mhz.yaml");
  expect_problem(with(file, "coreset0_index: 12", "coreset0_index: 10"),
                 "cell.coreset0_index: 10 with GSCN 7839: CORESET 0 is not inside the carrier");
  expect_problem(with(file, "gscn: 7839", "gscn: 7840"),
                 "cell.coreset0_index: 12 with GSCN 7840: CORESET 0 is not inside the carrier");
  expect_problem(with(file, "gscn: 7839", "gscn: 7850"),
                 "cell.gscn: 7850: the SSB is not inside the carrier");
  expect_problem(with(file, "632628", "632629"),
                 "cell.dl_carrier_center_arfcn: 632629: not on the 30 kHz raster");
  expect_problem(with(file, "632628", "0"), "cell.dl_carrier_center_arfcn: 0: not on");
  expect_problem(with(file, "632628", "620666"),
                 "cell.dl_carrier_center_arfcn: 620666: the channel leaves 3300-3800 MHz");
  expect_problem(with(file, "gscn: 7839", "gscn: 7700"), "cell.gscn: 7700 is out of range");
  expect_problem(with(file, "bandwidth_mhz: 20", "bandwidth_mhz: 30"),
                 "cell.bandwidth_mhz: 30: not 20 or 40");
  // The same place is right for 40 MHz.
  EXPECT_TRUE(load(with(with(file, "bandwidth_mhz: 20", "bandwidth_mhz: 40"), "coreset0_index: 12",
                        "coreset0_index: 10"))
                  .result);
}

// The raster points that phy.md 1.3 allows for the carrier 640000 of 20 MHz: 7915 with index 10,
// 7916 with 11 and 12. What is found is also what the start of the process logs.
TEST(GnbConfigRules, RasterPointIsFoundIfNoneIsGiven) {
  const std::string file = with(read_file("n78_20mhz.yaml"), "632628", "640000");
  struct Case {
    const char *gscn, *index;  // lines of the file
    const char *shown_gscn, *shown_index;
    uint32_t ssb_arfcn;
  };
  for (const Case& c :
       {Case{"", "", "7916", "12", 640032}, Case{"gscn: 7915", "", "7915", "10", 639936},
        Case{"", "coreset0_index: 10", "7915", "10", 639936},
        Case{"", "coreset0_index: 11", "7916", "11", 640032},
        Case{"gscn: 7916", "coreset0_index: 11", "7916", "11", 640032}}) {
    const Loaded loaded = load(with(with(file, "gscn: 7839 ", std::string(c.gscn) + " "),
                                    "coreset0_index: 12 ", std::string(c.index) + " "));
    ASSERT_TRUE(loaded.result) << loaded.result.error().message;
    EXPECT_EQ(loaded.config.cell.phy.ssb_arfcn, c.ssb_arfcn);
    EXPECT_EQ(std::to_string(loaded.config.cell.coreset0_index), c.shown_index);
    const ConfigEntry gscn = shown(loaded, "cell.gscn");
    EXPECT_EQ(gscn.value, c.shown_gscn);
    EXPECT_EQ(gscn.from_file, *c.gscn != '\0');
    const ConfigEntry index = shown(loaded, "cell.coreset0_index");
    EXPECT_EQ(index.value, c.shown_index);
    EXPECT_EQ(index.from_file, *c.index != '\0');
  }
}

TEST(GnbConfigRules, Addresses) {
  const std::string file = read_file("n78_20mhz.yaml");
  const std::string any = "0.0.0.0 is not the address of an interface";
  expect_problem(with(file, "local_address: 127.0.0.2 ", "local_address: 0.0.0.0 "),
                 "ngap.local_address: " + any);
  expect_problem(with(file, "amf_address: 127.0.0.1", "amf_address: 0.0.0.0"),
                 "ngap.amf_address: " + any);
  expect_problem(with(file, "n3:\n  address: 127.0.0.2", "n3:\n  address: 0.0.0.0"),
                 "n3.address: " + any);
  expect_problem(with(file, "n3:\n  address: 127.0.0.2", "n3:\n  address: ''"),
                 "n3.address: expected an IPv4 address");
  for (const char* wrong : {"", "localhost", "127.0.0", "127.0.0.256", "::1", "127.0.0.1:38412"}) {
    expect_problem(
        with(file, "amf_address: 127.0.0.1", std::string("amf_address: '") + wrong + "'"),
        "ngap.amf_address: expected an IPv4 address");
  }
  expect_problem(with(file, "  amf_address: 127.0.0.1\n", ""), "ngap.amf_address");
  expect_problem(with(file, "ngap:", "ngap_:"), "ngap.local_address: required key is missing");
}

TEST(GnbConfigRules, Identities) {
  const std::string file = read_file("n78_20mhz.yaml");
  const auto changed = [&](const std::string& from, const std::string& to) {
    const Loaded loaded = load(with(file, from, to));
    EXPECT_TRUE(loaded.result) << loaded.result.error().message;
    return loaded.config;
  };
  const GnbConfig wide =
      changed("gnb_id: 1\n  gnb_id_bits: 22", "gnb_id: 0xFFFFFFFF\n  gnb_id_bits: 32");
  EXPECT_EQ(wide.cell.nr_cell_identity, uint64_t{0xFFFFFFFF} << 4 | 1);
  expect_problem(with(file, "gnb_id: 1", "gnb_id: 0x400000"), "ngap.gnb_id");
  expect_problem(with(file, "cell_id: 1 ", "cell_id: 0x4000 "), "cell.cell_id");
  expect_problem(with(file, "gnb_id_bits: 22", "gnb_id_bits: 21"), "ngap.gnb_id_bits");
  expect_problem(with(file, "ran_node_name: gstack-gnb", "ran_node_name: 'a_b'"),
                 "ngap.ran_node_name");

  const GnbConfig plmn = changed("mnc: \"01\"", "mnc: \"012\"");
  EXPECT_EQ(plmn.cell.plmn.mnc, 12);
  EXPECT_EQ(plmn.cell.plmn.mnc_digits, 3);
  expect_problem(with(file, "mcc: \"001\"", "mcc: \"01\""), "cell.plmn.mcc: expected 3 digits");
  expect_problem(with(file, "mnc: \"01\"", "mnc: \"1\""), "cell.plmn.mnc: expected 2 or 3 digits");
  expect_problem(with(file, "mnc: \"01\"", "mnc: \"0x1\""), "cell.plmn.mnc");
  expect_problem(with(file, "mnc: \"01\"", "mnc: \"\""), "cell.plmn.mnc: expected 2 or 3 digits");
  expect_problem(with(file, "mcc: \"001\"", "mcc: \"\""), "cell.plmn.mcc: expected 3 digits");
  expect_problem(with(file, "tac: 1", "tac: 0"), "cell.tac");
  expect_problem(with(file, "tac: 1", "tac: 0xFFFFFE"), "cell.tac: 24 bits without");
  EXPECT_EQ(changed("tac: 1", "tac: 0xABCDEF").cell.tac, 0xABCDEFU);

  const GnbConfig sliced = changed("- { sst: 1 }", "- { sst: 1 }\n    - { sst: 2, sd: 0xABCDEF }");
  ASSERT_EQ(sliced.cell.slices.size(), 2U);
  EXPECT_FALSE(sliced.cell.slices[0].has_sd);
  EXPECT_TRUE(sliced.cell.slices[1].has_sd);
  EXPECT_EQ(sliced.cell.slices[1].sd, 0xABCDEFU);
  std::string many;
  for (int sst = 0; sst < 9; ++sst) many += "- { sst: " + std::to_string(sst) + " }\n    ";
  expect_problem(with(file, "- { sst: 1 }", many), "cell.slices: more than 8 slices");
  expect_problem(with(file, "slices:\n    - { sst: 1 }", "slices: []"),
                 "cell.slices: the list is empty");
}

TEST(GnbConfigRules, ValuesThatReachSib1) {
  const std::string file = read_file("n78_20mhz.yaml");
  const Loaded power = load(with(file, "tx_power_dbm: 0", "tx_power_dbm: 10.5"));
  ASSERT_TRUE(power.result);
  EXPECT_EQ(power.config.cell.ss_pbch_block_power_dbm, -17);  // 10.5 - 27.87
  expect_problem(with(file, "max_ue: 32", "max_ue: 32\n  p0_nominal_pusch_dbm: -95"),
                 "cell.p0_nominal_pusch_dbm: not a multiple of 2 dB");
  expect_problem(with(file, "max_ue: 32", "max_ue: 32\n  default_paging_cycle_frames: 100"),
                 "cell.default_paging_cycle_frames: no such value: 100");
  expect_problem(with(file, "{ enabled: false }", "{ enabled: true, window_slots: 21 }"),
                 "cell.sib2.window_slots: no such value: 21");
  expect_problem(with(file, "{ enabled: false }", "{ enabled: true, period_frames: 33 }"),
                 "cell.sib2.period_frames: no such value: 33");
  expect_problem(
      with(file, "{ enabled: false }", "{ enabled: true, period_frames: 8, window_slots: 320 }"),
      "cell.sib2.window_slots: longer than the period");
  // -30 dBm over 12 * 106 subcarriers are -61 dBm for each; ss-PBCH-BlockPower ends at -60.
  expect_problem(with(read_file("n78_40mhz.yaml"), "tx_power_dbm: 0", "tx_power_dbm: -30"),
                 "cell.tx_power_dbm: -61 dBm per subcarrier; SIB1 can say -60 to 50");
  EXPECT_TRUE(load(with(file, "tx_power_dbm: 0", "tx_power_dbm: -30")).result);
  const Loaded sib2 = load(with(file, "{ enabled: false }", "{ enabled: true, window_slots: 40 }"));
  ASSERT_TRUE(sib2.result);
  EXPECT_TRUE(sib2.config.si.sib2);
  EXPECT_EQ(sib2.config.si.window_slots, 40);
  EXPECT_EQ(sib2.config.si.period_frames, 32);
}

TEST(GnbConfigRules, Algorithms) {
  const std::string file = read_file("n78_20mhz.yaml");
  const Loaded loaded = load(with(file, "[NIA2, NIA1]", "[NIA0]"));
  ASSERT_TRUE(loaded.result);
  ASSERT_EQ(loaded.config.rrc.integrity_order.size(), 1U);
  EXPECT_EQ(loaded.config.rrc.integrity_order[0], NiaId::Nia0);
  expect_problem(with(file, "[NIA2, NIA1]", "[NIA2, NEA1]"),
                 "security.integrity_order[1]: not an algorithm of this list");
  expect_problem(with(file, "[NIA2, NIA1]", "[NIA2, NIA2]"), "listed twice");
  // PDCP has no ZUC.
  expect_problem(with(file, "[NIA2, NIA1]", "[NIA2, NIA3]"),
                 "security.integrity_order[1]: NIA3 is not supported");
  expect_problem(with(file, "[NEA2, NEA1, NEA0]", "[NEA3, NEA2]"),
                 "security.ciphering_order[0]: NEA3 is not supported");
  expect_problem(with(file, "[NIA2, NIA1]", "[]"), "security.integrity_order: the list is empty");
  expect_problem(with(file, "[NEA2, NEA1, NEA0]", "[]"),
                 "security.ciphering_order: the list is empty");
  expect_problem(with(file, "rrc:", "rrc:\n  unknown_key: 1"), "rrc.unknown_key");
}

// --- Paging frames ----------------------------------------------------------------------------

// TS 38.304 V17.11.0 7.1 with N = T / 2, PF_offset = 0
TEST(RrcPaging, FramesOfTheFormula) {
  CellConfig cell = load(read_file("n78_20mhz.yaml")).config.cell;
  for (const uint16_t ue_cycle : std::array<uint16_t, 5>{0, 32, 64, 128, 256}) {
    const uint32_t cycle = ue_cycle == 0 ? 128 : std::min<uint32_t>(ue_cycle, 128);
    for (uint32_t tmsi = 0xABCDE000; tmsi < 0xABCDE000 + 1100; ++tmsi) {
      const FiveGSTmsi ue{.amf_set = 1023, .amf_pointer = 63, .tmsi = tmsi};
      const uint64_t s_tmsi = uint64_t{1023} << 38 | uint64_t{63} << 32 | tmsi;
      const PagingFrames frames = paging_frames(cell, ue, ue_cycle);
      ASSERT_EQ(frames.cycle_frames, cycle);
      for (uint32_t sfn = 0; sfn < 256; ++sfn) {  // a multiple of every cycle
        const bool paging = sfn % cycle == cycle / (cycle / 2) * (s_tmsi % 1024 % (cycle / 2));
        ASSERT_EQ(sfn % frames.cycle_frames == frames.offset, paging) << sfn;
      }
    }
  }
}

}  // namespace
}  // namespace gstack::ran::rrc::test
