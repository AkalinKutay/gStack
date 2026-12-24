// One call whose SDP comes from the fuzzer: created, changed, refused by the SMF and ended. The
// fakes abort if the PCF breaks a rule of core-network.md 8.2.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/pcf/pcf.h"
#include "tests/core/fakes/fake_core.h"
#include "tests/core/fakes/fake_pcf.h"
#include "tests/core/pcf/support.h"

namespace gstack::core::pcf::test {
namespace {

constexpr uint64_t kMaxRate = 0xFFFFFFFF;

// Bits of the first octet put a correct m= line in front, otherwise few inputs get past it.
std::string sdp(std::string_view text, bool correct_start, std::string_view port) {
  std::string out;
  if (correct_start) {
    out.append("m=audio ").append(port).append(" RTP/AVP 96\r\n");
  }
  return out.append(text);
}

void check_rules(const fakes::FakeSmPolicySink& smf, const PduSessionKey& key) {
  const std::vector<PccRule> rules = smf.rules(key);
  GSTACK_ASSERT(rules.size() <= 2);
  for (const PccRule& rule : rules) {
    GSTACK_ASSERT(rule.ul.remote_ip == kIpB && rule.dl.remote_ip == kIpB);
    GSTACK_ASSERT(rule.ul.protocol == 17 && rule.dl.protocol == 17);
    // RTP with a multiplexed RTCP: three rates of 32 bits
    GSTACK_ASSERT(rule.mbr.ul <= 3 * kMaxRate && rule.mbr.dl <= 3 * kMaxRate);
    GSTACK_ASSERT(rule.gbr.ul == rule.mbr.ul && rule.gbr.dl == rule.mbr.dl);
  }
  if (!rules.empty()) {
    GSTACK_ASSERT(rules[0].ul.remote_port != 0 && rules[0].dl.local_port != 0);
  }
}

void run(std::string_view input) {
  if (input.empty()) {
    return;
  }
  const auto flags = static_cast<unsigned char>(input.front());
  input.remove_prefix(1);
  const size_t half = input.size() / 2;
  const bool same_port = (flags & 4U) != 0;
  AfSession request = af_session(
      Side::a, {sdp(input.substr(0, half), (flags & 1U) != 0, "49152"),
                sdp(input.substr(half), (flags & 2U) != 0, same_port ? "49152" : "50000")});
  if (same_port) {
    request.media[0].sub_components = {{1, flows(kIpA, 49152, kIpB, 49152)}};
  }

  const PduSessionKey key{{"001010000000001"}, 2};
  fakes::FakeCore core;
  fakes::FakeSmPolicySink smf(core);
  fakes::FakeAfEventSink dia(core);
  Pcf pcf({"ims", {MediaType::audio}}, core);
  pcf.set_policy_sink(&smf);
  pcf.set_event_sink(&dia);
  smf.set_control(&pcf);
  smf.open_session(key, {"ims", {}, kIpA});

  const Result<AppSessionId> direct = pcf.create(request);
  core.run_events();
  check_rules(smf, key);
  if (direct) {
    pcf.remove(direct.value());
  }
  GSTACK_ASSERT(smf.rules(key).empty());

  const Result<AppSessionId> call = pcf.create(af_session(Side::a, kCall));
  GSTACK_ASSERT(static_cast<bool>(call));
  core.run_events();
  smf.fail_installs = (flags & 8U) != 0;
  const Result<void> changed = pcf.update(call.value(), request);
  GSTACK_ASSERT(static_cast<bool>(changed) == static_cast<bool>(direct));
  core.run_events();
  check_rules(smf, key);
  pcf.remove(call.value());
  GSTACK_ASSERT(smf.rules(key).empty());
}

}  // namespace
}  // namespace gstack::core::pcf::test

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  gstack::core::pcf::test::run({reinterpret_cast<const char*>(data), size});
  return 0;
}
