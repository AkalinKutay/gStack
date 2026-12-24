#include "ran/rrc/cell/gnb_config.h"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#include "ran/rrc/cell/cell_config.h"

namespace gstack::ran::rrc {
namespace {

// A numeric IPv4 address of one interface. The wildcard is refused: an SCTP association would offer
// the AMF every address of the machine (ran-protocols.md 7.1), and on N3 the UPF, which may run on
// the same machine, could not bind port 2152 (core-network.md 6.4).
// Required unless there is a fallback.
void bind_address(ConfigNode& node, std::string_view key, IpAddress& address,
                  std::string_view fallback = {}) {
  std::string text(fallback);
  if (fallback.empty()) {
    node.required(key, text);
    if (!node.has(key)) return;
  } else {
    node.optional(key, text);
  }
  ConfigNode child = node.child(key);
  in_addr parsed{};
  if (inet_pton(AF_INET, text.c_str(), &parsed) != 1) {
    child.fail("expected an IPv4 address, got '" + text + "'");
    return;
  }
  if (parsed.s_addr == htonl(INADDR_ANY)) {
    child.fail("0.0.0.0 is not the address of an interface");
    return;
  }
  address = {};
  std::memcpy(address.bytes.data(), &parsed.s_addr, sizeof(parsed.s_addr));
  address.len = sizeof(parsed.s_addr);
}

// A list of names by preference; `order` has the default. unsupported: a name that the standard
// knows and PDCP does not.
template <class E, size_t N>
void bind_order(ConfigNode& node, std::string_view key,
                std::initializer_list<std::pair<std::string_view, E>> names,
                std::string_view unsupported, StaticVector<E, N>& order) {
  if (!node.has(key)) {
    std::string shown;
    for (const E value : order) {
      const auto* const item = std::find_if(names.begin(), names.end(),
                                            [&](const auto& name) { return name.second == value; });
      shown.append(shown.empty() ? "[" : ", ").append(item->first);
    }
    shown.append("]");
    node.optional(key, shown);
    return;
  }
  ConfigNode list = node.child(key);
  StaticVector<E, N> given;
  for (ConfigNode& entry : list.items()) {
    std::string name;
    entry.value(name);
    if (name == unsupported) {
      entry.fail(name + " is not supported");
      return;
    }
    const auto* const known = std::find_if(names.begin(), names.end(),
                                           [&](const auto& item) { return item.first == name; });
    if (known == names.end()) {
      entry.fail("not an algorithm of this list: '" + name + "'");
      return;
    }
    if (std::find(given.begin(), given.end(), known->second) != given.end() ||
        !given.try_push_back(known->second)) {
      entry.fail("listed twice");
      return;
    }
  }
  if (given.empty()) {
    list.fail("the list is empty");
    return;
  }
  order = given;
}

void bind_mac(ConfigNode& root, MacConfig& mac) {
  mac = {.ul_proactive_grant = true,
         .ul_max_cb_per_slot = 14,
         .rlf_dtx_count = 100,
         .pf_time_constant_ms = 100,
         .olla_step_db = 0.5F,
         .olla_target_bler = 0.1F};
  // In the section of the cell, because it depends on the bandwidth and on L1 (2.4).
  root.child("cell").optional("ul_max_cb_per_slot", mac.ul_max_cb_per_slot, {1, 255});
  ConfigNode node = root.child("mac");
  node.optional("ul_proactive_grant", mac.ul_proactive_grant);
  node.optional("rlf_dtx_count", mac.rlf_dtx_count, {1, 10000});
  node.optional("pf_time_constant_ms", mac.pf_time_constant_ms, {1, 10000});
  node.optional("olla_step_db", mac.olla_step_db, {0.01F, 3.0F});
  node.optional("olla_target_bler", mac.olla_target_bler, {0.001F, 0.5F});
}

void bind_rrc(ConfigNode& root, RrcConfig& rrc) {
  rrc.inactivity_timer_ms = 10000;
  rrc.procedure_guard_ms = 1000;
  rrc.gbr_load_limit = 0.7F;
  rrc.cipher_order.clear();
  for (const NeaId nea : {NeaId::Nea2, NeaId::Nea1, NeaId::Nea0}) rrc.cipher_order.push_back(nea);
  rrc.integrity_order.clear();
  for (const NiaId nia : {NiaId::Nia2, NiaId::Nia1}) rrc.integrity_order.push_back(nia);

  ConfigNode node = root.child("rrc");
  node.optional("inactivity_timer_ms", rrc.inactivity_timer_ms, {1000, 3'600'000});
  node.optional("procedure_guard_ms", rrc.procedure_guard_ms, {100, 10000});
  node.optional("gbr_load_limit", rrc.gbr_load_limit, {0.0F, 1.0F});
  // The keys of the core (core-network.md 7.5). NIA0 protects nothing; it is for tests.
  ConfigNode security = root.child("security");
  bind_order<NeaId>(security, "ciphering_order",
                    {{"NEA0", NeaId::Nea0}, {"NEA1", NeaId::Nea1}, {"NEA2", NeaId::Nea2}}, "NEA3",
                    rrc.cipher_order);
  bind_order<NiaId>(security, "integrity_order",
                    {{"NIA0", NiaId::Nia0}, {"NIA1", NiaId::Nia1}, {"NIA2", NiaId::Nia2}}, "NIA3",
                    rrc.integrity_order);
}

void bind_ngap(ConfigNode& root, NgapConfig& ngap) {
  ngap.amf_port = 38412;  // TS 38.412 V17.1.0 7
  ngap.gnb_id_bits = 22;
  ngap.ran_node_name = "gstack-gnb";
  ConfigNode node = root.child("ngap");
  bind_address(node, "local_address", ngap.local_address);
  bind_address(node, "amf_address", ngap.amf_address);
  node.optional("amf_port", ngap.amf_port, {1, 65535});
  // TS 38.413 V17.15.0 9.3.1.6
  node.optional("gnb_id_bits", ngap.gnb_id_bits, {22, 32});
  const uint32_t last_id = 0xFFFFFFFFU >> (32 - std::clamp<unsigned>(ngap.gnb_id_bits, 22, 32));
  node.required("gnb_id", ngap.gnb_id, {0, last_id});
  node.optional("ran_node_name", ngap.ran_node_name);
  // PrintableString (SIZE(1..150, ...)), TS 38.413 V17.15.0 9.4.5
  const std::string_view name = ngap.ran_node_name;
  const auto printable = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           std::string_view(" '()+,-./:=?").find(c) != std::string_view::npos;
  };
  if (name.empty() || name.size() > 150 || !std::all_of(name.begin(), name.end(), printable)) {
    node.child("ran_node_name").fail("1 to 150 letters, digits, spaces or '()+,-./:=?");
  }
}

}  // namespace

void bind(ConfigNode& root, GnbConfig& config) {
  bind_ngap(root, config.ngap);
  ConfigNode cell = root.child("cell");
  bind(cell, config.ngap.gnb_id, config.ngap.gnb_id_bits, config.cell, config.si);
  bind_mac(root, config.mac);
  bind_rrc(root, config.rrc);
  ConfigNode n3 = root.child("n3");
  bind_address(n3, "address", config.n3.local_address, "127.0.0.2");  // ran-protocols.md 7.3
}

}  // namespace gstack::ran::rrc
