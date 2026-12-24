#include "tests/ims/client/config.h"

#include <fmt/format.h>

#include <algorithm>
#include <span>
#include <string_view>
#include <utility>

#include "common/config/config.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

void read_milliseconds(ConfigNode& node, std::string_view key, std::chrono::milliseconds& out,
                       uint32_t min) {
  auto value = static_cast<uint32_t>(out.count());
  node.optional(key, value, {min, 600000});
  out = std::chrono::milliseconds(value);
}

// True if the key is there and valid.
bool read_hex(ConfigNode& node, std::string_view key, std::span<uint8_t> out) {
  std::string text;
  node.optional(key, text);
  if (text.empty()) return false;
  if (!from_hex(text, out)) {
    node.child(key).fail(fmt::format("expected {} hexadecimal digits", out.size() * 2));
    return false;
  }
  return true;
}

void read_ue(ConfigNode node, ClientConfig& config) {
  node.optional("interface", config.interface);
  node.optional("address", config.address);
  node.required("pcscf", config.pcscf);
  node.optional("pcscf_port", config.pcscf_port, {1, 65535});
  node.optional("port", config.port, {1, 65535});
  if (config.interface.empty() && config.address.empty()) {
    node.fail("address or interface is needed");
  }
}

// TS 23.003 V17.11.0, 13.2 to 13.4B: what a UE without ISIM derives from the IMSI.
void read_identity(ConfigNode node, ClientConfig& config) {
  std::string imsi;
  uint32_t mnc_digits = 2;
  node.required("imsi", imsi);
  node.optional("mnc_digits", mnc_digits, {2, 3});
  if (imsi.size() < 6 || imsi.size() > 15 ||
      !std::ranges::all_of(imsi, [](char c) { return c >= '0' && c <= '9'; })) {
    if (!imsi.empty()) node.child("imsi").fail("expected 6 to 15 digits");
    return;
  }
  config.domain = fmt::format("ims.mnc{:0>3}.mcc{}.3gppnetwork.org", imsi.substr(3, mnc_digits),
                              imsi.substr(0, 3));
  node.optional("domain", config.domain);
  config.impi = fmt::format("{}@{}", imsi, config.domain);
  config.impu = fmt::format("sip:{}", config.impi);
  node.optional("impi", config.impi);
  node.optional("impu", config.impu);
  node.optional("imei", config.imei);
  if (config.imei.size() < 14) node.child("imei").fail("expected at least 14 digits");
}

void read_sim(ConfigNode node, ClientConfig& config) {
  if (!read_hex(node, "k", config.k)) node.fail("k is needed");
  Block op{};
  const bool has_opc = read_hex(node, "opc", config.opc);
  const bool has_op = read_hex(node, "op", op);
  if (has_opc == has_op) node.fail("exactly one of opc and op is needed");
  if (has_op) config.opc = Milenage::derive_opc(config.k, op);
  Sqn sqn{};
  if (read_hex(node, "sqn", sqn)) {
    for (const uint8_t byte : sqn) config.sqn = config.sqn << 8 | byte;
  }
}

void read_security(ConfigNode node, ClientConfig& config) {
  node.choice("mode", config.security,
              {{"ipsec", SecurityMode::ipsec},
               {"none", SecurityMode::none},
               {"announced", SecurityMode::announced}});
  node.optional("announce_protocol", config.announce_protocol);
  for (ConfigNode& item : node.child("offers").items()) {
    std::string text;
    item.value(text);
    std::string_view ealg = text;
    const std::string_view alg = take_until(ealg, '/');
    if (alg.empty() || ealg.empty()) item.fail("expected integrity/encryption");
    config.offers.push_back({.alg = std::string(alg), .ealg = std::string(ealg)});
  }
  if (config.offers.empty()) config.offers.push_back({.alg = "hmac-sha-1-96", .ealg = "null"});
}

void read_registration(ConfigNode node, ClientConfig& config) {
  node.optional("expires_s", config.expires_s, {1, 600000});
  node.optional("renew", config.renew);
  node.optional("subscribe", config.subscribe);
  node.choice("nonce_count", config.nonce_count,
              {{"increment", NonceCount::increment}, {"repeat", NonceCount::repeat}});
  node.choice("auts_form", config.auts_form,
              {{"empty_response", AutsForm::empty_response},
               {"no_response", AutsForm::no_response},
               {"computed_response", AutsForm::computed_response}});
}

void read_sip(ConfigNode node, ClientConfig& config) {
  read_milliseconds(node, "t1_ms", config.timers.t1, 1);
  read_milliseconds(node, "t2_ms", config.timers.t2, 1);
  read_milliseconds(node, "t4_ms", config.timers.t4, 1);
  node.choice("transport", config.transport,
              {{"auto", TransportChoice::automatic},
               {"udp", TransportChoice::udp},
               {"tcp", TransportChoice::tcp}});
  node.optional("access_network", config.access_network);
  for (ConfigNode& item : node.child("tolerate").items()) {
    std::string text;
    item.value(text);
    std::string known;
    const auto names = deviation_names();
    const auto it = std::ranges::find(names, text, &std::pair<std::string_view, Deviation>::first);
    if (it != names.end()) {
      config.tolerate.push_back(it->second);
      continue;
    }
    for (const auto& [name, deviation] : names)
      known += (known.empty() ? "" : ", ") + std::string(name);
    item.fail("expected one of: " + known);
  }
}

void read_call(ConfigNode node, ClientConfig& config) {
  node.optional("preconditions", config.preconditions);
  node.optional("reserve", config.reserve);
  read_milliseconds(node, "reserve_delay_ms", config.reserve_delay, 0);
  node.optional("answer", config.answer);
  read_milliseconds(node, "answer_delay_ms", config.answer_delay, 0);
  node.optional("rtp_port", config.rtp_port, {1024, 65000});
  if (config.rtp_port % 2 != 0) node.child("rtp_port").fail("expected an even port");
  for (ConfigNode& item : node.child("codecs").items()) {
    std::string text;
    item.value(text);
    std::string_view rate = text;
    const std::string_view name = take_until(rate, '/');
    const CodecProfile* codec = find_codec(name, parse_number<uint32_t>(rate).value_or(0));
    if (codec != nullptr) {
      config.codecs.push_back(codec);
      continue;
    }
    std::string known;
    for (const CodecProfile& c : known_codecs()) {
      known += fmt::format("{}{}/{}", known.empty() ? "" : ", ", c.name, c.bitrate);
    }
    item.fail("expected one of: " + known);
  }
  if (config.codecs.empty()) {
    config.codecs = {find_codec("EVS", 24400), find_codec("AMR-WB", 23850),
                     find_codec("AMR", 12200)};
  }
}

}  // namespace

Result<ClientConfig> load_config(const std::string& path) {
  Result<ConfigNode> file = ConfigNode::load(path);
  if (!file) return file.error();
  ConfigNode& root = file.value();
  ClientConfig config;
  read_ue(root.child("ue"), config);
  read_identity(root.child("identity"), config);
  read_sim(root.child("sim"), config);
  read_security(root.child("security"), config);
  read_registration(root.child("registration"), config);
  read_sip(root.child("sip"), config);
  read_call(root.child("call"), config);
  if (Result<void> valid = root.finish(); !valid) return valid.error();
  return config;
}

}  // namespace gstack::ims_client
