#include "tests/ims/client/config.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;

class ConfigFile : public testing::Test {
 protected:
  void TearDown() override { std::remove(path_.c_str()); }

  Result<ClientConfig> load(std::string_view yaml) {
    std::ofstream(path_, std::ios::binary) << yaml;
    return load_config(path_);
  }

  std::string path_ = testing::TempDir() + "ims_client_config_" + random_token() + ".yaml";
};

// The example shows the defaults, so it has to give the same values as the shortest file.
TEST_F(ConfigFile, ExampleShowsTheDefaults) {
  const Result<ClientConfig> example = load_config(GSTACK_IMS_CLIENT_DIR "/ims_client.yaml");
  ASSERT_TRUE(example) << example.error().message;
  const Result<ClientConfig> shortest = load(
      "ue: {address: 10.46.0.10, pcscf: 10.46.0.1}\n"
      "identity: {imsi: \"001010000000001\"}\n"
      "sim: {k: 465b5ce8b199b49faa5f0a2ee238a6bc, op: cdc202d5123e20f62b6d676ac72cb318}\n");
  ASSERT_TRUE(shortest) << shortest.error().message;
  for (const ClientConfig& config : {example.value(), shortest.value()}) {
    EXPECT_EQ(config.address, "10.46.0.10");
    EXPECT_EQ(config.pcscf, "10.46.0.1");
    EXPECT_EQ(config.pcscf_port, 5060);
    // ims.md 2.1; TS 23.003, 13.2 to 13.4B.
    EXPECT_EQ(config.domain, "ims.mnc001.mcc001.3gppnetwork.org");
    EXPECT_EQ(config.impi, "001010000000001@ims.mnc001.mcc001.3gppnetwork.org");
    EXPECT_EQ(config.impu, "sip:001010000000001@ims.mnc001.mcc001.3gppnetwork.org");
    EXPECT_EQ(to_hex(config.opc), "cd63cb71954a9f4e48a5994e37a02baf");  // TS 35.208, set 1
    EXPECT_EQ(config.sqn, 0U);
    EXPECT_EQ(config.security, SecurityMode::ipsec);
    ASSERT_EQ(config.offers.size(), 1U);
    EXPECT_EQ(config.offers[0].alg, "hmac-sha-1-96");
    EXPECT_EQ(config.offers[0].ealg, "null");
    EXPECT_EQ(config.expires_s, 600000U);
    // TS 24.229, Table 7.7.1.
    EXPECT_EQ(config.timers.t1, milliseconds(2000));
    EXPECT_EQ(config.timers.t2, milliseconds(16000));
    EXPECT_EQ(config.timers.t4, milliseconds(17000));
    EXPECT_EQ(config.timers.timeout(), milliseconds(128000));
    ASSERT_EQ(config.codecs.size(), 3U);
    EXPECT_EQ(config.codecs[0]->name, "EVS");
    EXPECT_TRUE(config.preconditions);
    EXPECT_TRUE(config.tolerate.empty());  // strict
  }
}

TEST_F(ConfigFile, ReadsWhatAScenarioChanges) {
  const Result<ClientConfig> loaded = load(
      "ue: {interface: tun0, pcscf: 10.46.0.1}\n"
      "identity: {imsi: \"310150123456789\", mnc_digits: 3, impu: \"sip:+1@x\"}\n"
      "sim: {k: 465b5ce8b199b49faa5f0a2ee238a6bc, opc: cd63cb71954a9f4e48a5994e37a02baf,"
      " sqn: \"ff9bb4d0b607\"}\n"
      "security: {mode: announced, offers: [hmac-md5-96/aes-cbc, \"null/aes-gcm\"]}\n"
      "registration: {auts_form: computed_response, nonce_count: repeat, renew: false}\n"
      "sip: {tolerate: [route, via_port]}\n"
      "call: {codecs: [AMR-WB/12650], answer: false, reserve_delay_ms: 50}\n");
  ASSERT_TRUE(loaded) << loaded.error().message;
  const ClientConfig& config = loaded.value();
  EXPECT_EQ(config.domain, "ims.mnc150.mcc310.3gppnetwork.org");
  EXPECT_EQ(config.impu, "sip:+1@x");
  EXPECT_EQ(config.sqn, 0xFF9BB4D0B607U);
  EXPECT_EQ(config.security, SecurityMode::announced);
  ASSERT_EQ(config.offers.size(), 2U);
  EXPECT_EQ(config.offers[1].ealg, "aes-gcm");
  EXPECT_EQ(config.auts_form, AutsForm::computed_response);
  EXPECT_EQ(config.nonce_count, NonceCount::repeat);
  EXPECT_FALSE(config.renew);
  EXPECT_EQ(config.tolerate, (std::vector{Deviation::route, Deviation::via_port}));
  ASSERT_EQ(config.codecs.size(), 1U);
  EXPECT_EQ(config.codecs[0]->bitrate, 12650U);
  EXPECT_EQ(config.reserve_delay, milliseconds(50));
}

TEST_F(ConfigFile, NeedsOneOperatorKey) {
  const std::string rest =
      "ue: {address: 10.46.0.10, pcscf: 10.46.0.1}\nidentity: {imsi: \"001010000000001\"}\n"
      "sim: {k: 465b5ce8b199b49faa5f0a2ee238a6bc";
  const std::string op = ", op: cdc202d5123e20f62b6d676ac72cb318";
  const std::string opc = ", opc: cd63cb71954a9f4e48a5994e37a02baf";
  EXPECT_TRUE(load(rest + op + "}"));
  EXPECT_TRUE(load(rest + opc + "}"));
  EXPECT_FALSE(load(rest + "}"));
  EXPECT_FALSE(load(rest + op + opc + "}"));
}

TEST_F(ConfigFile, ReportsEveryProblem) {
  const Result<ClientConfig> loaded = load(
      "ue: {port: 70000}\n"
      "identity: {imsi: 12x}\n"
      "sim: {k: 12}\n"
      "security: {offers: [sha1]}\n"
      "call: {codecs: [G722/64000], rtp_port: 49153}\n"
      "sip: {tolerate: [everything]}\n"
      "extra: 1\n");
  ASSERT_FALSE(loaded);
  const std::string& problems = loaded.error().message;
  for (const std::string_view key :
       {"ue: address or interface", "ue.pcscf", "ue.port", "identity.imsi", "sim.k",
        "sim: ", "security.offers", "sip.tolerate", "call.codecs", "call.rtp_port", "extra"}) {
    EXPECT_NE(problems.find(key), std::string::npos) << key << "\n" << problems;
  }
}

}  // namespace
}  // namespace gstack::ims_client
