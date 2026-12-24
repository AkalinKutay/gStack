#include "radio/loopback/config.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cmath>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

#include "radio/api/config.h"

namespace gstack::radio {
namespace {

RadioSettings settings_for(double sample_rate_hz) {
  RadioSettings settings;
  settings.radio.sample_rate_hz = sample_rate_hz;
  return settings;
}

TEST(RadioSettings, LoopbackFileIsComplete) {
  for (const bool wide : {false, true}) {
    ConfigNode root = ConfigNode::load(GSTACK_CONFIGS_DIR "/radio/loopback.yaml").value();
    RadioSettings settings = settings_for(wide ? 46'080'000 : 23'040'000);
    HubSettings hub;
    bind(root, settings);
    ConfigNode section = root.child("loopback");
    bind(section, hub);
    const Result<void> result = root.finish();
    ASSERT_TRUE(result) << result.error().message;

    EXPECT_EQ(settings.driver, "loopback");
    // platform.md 1.2 and 1.3
    EXPECT_EQ(settings.radio.slot_samples, wide ? 23'040U : 11'520U);
    EXPECT_EQ(settings.radio.samples_per_packet, wide ? 2560U : 1920U);
    EXPECT_EQ(settings.radio.tx_lead_samples, wide ? 460U : 230U);
    EXPECT_EQ(settings.radio.tx_tail_samples, wide ? 460U : 230U);
    EXPECT_EQ(settings.radio.tx_min_lead_us, 100U);
    EXPECT_EQ(settings.delivery_delay_ns, 0);

    EXPECT_EQ(hub.endpoints, 2U);
    ASSERT_EQ(hub.links.size(), 2U);
    EXPECT_EQ(hub.links[1].from, 1U);
    EXPECT_EQ(hub.links[1].link.noise_dbfs, -60.0F);
    const auto rate = static_cast<uint32_t>(settings.radio.sample_rate_hz);
    const std::shared_ptr<ChannelHub> made = make_hub(hub, rate, SlotClock::Mode::stepped).value();
    const Result<ChannelPort> port = ChannelPort::attach(made, 1);
    EXPECT_TRUE(port) << port.error().message;
  }
}

TEST(HubSettings, HubKeepsItsPlaceForAnExpectedRestart) {
  HubSettings settings;
  settings.endpoints = 2;
  settings.expect_restart = {0};
  const std::shared_ptr<ChannelHub> hub =
      make_hub(settings, 23'040'000, SlotClock::Mode::stepped).value();
  for (const uint32_t endpoint : {0U, 1U}) {
    ChannelPort port = ChannelPort::attach(hub, endpoint).value();
    ASSERT_TRUE(port.start(0, 1000));
    port.stop();
    EXPECT_EQ(static_cast<bool>(port.start(0, 1000)), endpoint == 0);
  }
}

TEST(RadioSettings, FileDriverFileIsComplete) {
  ConfigNode root = ConfigNode::load(GSTACK_CONFIGS_DIR "/radio/file.yaml").value();
  RadioSettings settings = settings_for(46'080'000);
  bind(root, settings);
  const Result<void> result = root.finish();
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(settings.driver, "file");
  EXPECT_EQ(settings.rx_path, "rx.sigmf-meta");
  EXPECT_EQ(settings.tx_path, "tx.sigmf-meta");
}

class SettingsTest : public testing::Test {
 protected:
  void TearDown() override { unlink(path_.c_str()); }

  // Every problem of the file, for a cell at 23.04 MS/s; empty if there is none.
  std::string problems(std::string_view yaml) {
    std::ofstream(path_) << yaml;
    ConfigNode root = ConfigNode::load(path_).value();
    settings_ = settings_for(23'040'000);
    bind(root, settings_);
    if (settings_.driver == "loopback") {
      ConfigNode section = root.child("loopback");
      bind(section, hub_);
    }
    const Result<void> result = root.finish();
    return result ? "" : result.error().message;
  }

  std::string path_ = testing::TempDir() + "gstack_radio_" + std::to_string(getpid()) + ".yaml";
  RadioSettings settings_;
  HubSettings hub_;
};

constexpr std::string_view kUhd = R"(driver: uhd
master_clock_hz: 46.08e6
tx_gain_db: 70.5
rx_antenna: TX/RX
clock_source: external
device_args: type=b200
rates:
  - sample_rate_hz: 46080000
    samples_per_packet: 2560
    wire_format: sc12
  - sample_rate_hz: 23040000
    samples_per_packet: 1920
    tx_rx_offset_samples: -7
    delivery_delay_ns: 27000
)";

TEST_F(SettingsTest, TakesTheEntryOfTheSampleRate) {
  EXPECT_EQ(problems(kUhd), "");
  EXPECT_EQ(settings_.driver, "uhd");
  EXPECT_EQ(settings_.radio.master_clock_hz, 46.08e6);
  EXPECT_EQ(settings_.radio.tx_gain_db, 70.5);
  EXPECT_EQ(settings_.radio.rx_antenna, "TX/RX");
  EXPECT_EQ(settings_.radio.clock_source, "external");
  EXPECT_EQ(settings_.radio.device_args, "type=b200");
  EXPECT_EQ(settings_.radio.wire_format, "sc16");
  EXPECT_EQ(settings_.radio.samples_per_packet, 1920U);
  EXPECT_EQ(settings_.radio.slot_samples, 11'520U);
  EXPECT_EQ(settings_.radio.tx_rx_offset_samples, -7);
  EXPECT_EQ(settings_.delivery_delay_ns, 27'000);
}

// platform.md 4.10: 27 us on USB until it was measured, 0 for the drivers without a device.
TEST_F(SettingsTest, DeliveryDelayDependsOnTheDriver) {
  const std::string rate = "rates: [{sample_rate_hz: 23040000, samples_per_packet: 1920}]\n";
  EXPECT_EQ(problems("driver: uhd\n" + rate), "");
  EXPECT_EQ(settings_.delivery_delay_ns, 27'000);
  EXPECT_EQ(problems("driver: file\nfile: {tx: x}\n" + rate), "");
  EXPECT_EQ(settings_.delivery_delay_ns, 0);
  EXPECT_EQ(problems("driver: loopback\nloopback: {endpoints: 1, seed: 1}\n" + rate), "");
  EXPECT_EQ(settings_.delivery_delay_ns, 0);
  EXPECT_EQ(problems("driver: uhd\nrates: [{sample_rate_hz: 23040000, samples_per_packet: 1920, "
                     "delivery_delay_ns: 19200}]\n"),
            "");
  EXPECT_EQ(settings_.delivery_delay_ns, 19'200);
}

TEST_F(SettingsTest, NamesEveryMistake) {
  const auto expect_problem = [&](std::string_view yaml, std::string_view part) {
    const std::string found = problems(yaml);
    EXPECT_NE(found.find(part), std::string::npos) << yaml << "\n-> " << found;
  };
  const std::string rate = "rates: [{sample_rate_hz: 23040000, samples_per_packet: 1920}]\n";
  expect_problem(rate, "driver: required key is missing");
  expect_problem("driver: b210\n" + rate, "expected one of: uhd, file, loopback");
  expect_problem("driver: uhd\n", "no entry for the sample rate of the cell, 23040000 Hz");
  expect_problem("driver: uhd\n" + rate + "gain: 1\n", "gain: unknown key");
  expect_problem("driver: uhd\nrates: [{sample_rate_hz: 23040000, samples_per_packet: 2040}]\n",
                 "samples_per_packet does not divide the slot of 11520 samples");
  expect_problem("driver: uhd\nrates: [{sample_rate_hz: 23040001, samples_per_packet: 1}]\n",
                 "a slot of 500 us is not a whole number of samples");
  expect_problem(
      "driver: uhd\nrates: [{sample_rate_hz: 23040000, samples_per_packet: 1920}, "
      "{sample_rate_hz: 23040000, samples_per_packet: 1920}]\n",
      "second entry for this sample rate");
  expect_problem("driver: file\n" + rate, "file: needs rx, tx or both");
  expect_problem("driver: loopback\n" + rate, "loopback.endpoints: required key is missing");
  expect_problem("driver: loopback\n" + rate +
                     "loopback: {endpoints: 2, seed: 1, links: [{from: 0, to: 2}]}\n",
                 "loopback.links");
}

TEST_F(SettingsTest, ReadsEveryFieldOfALink) {
  EXPECT_EQ(problems(R"(driver: loopback
rates: [{sample_rate_hz: 23040000, samples_per_packet: 1920}]
loopback:
  endpoints: 3
  seed: 18446744073709551615
  expect_restart: [0, 2]
  links:
    - { from: 0, to: 2, delay_samples: 7, gain_db: -3.5, cfo_hz: -200, noise_dbfs: -55,
        tdl_profile: 2, doppler_hz: 100, erase_probability: 0.1, erase_samples: 11520 }
    - { from: 2, to: 0 }
)"),
            "");
  EXPECT_EQ(hub_.seed, UINT64_MAX);
  EXPECT_EQ(hub_.expect_restart, (std::vector<uint32_t>{0, 2}));
  ASSERT_EQ(hub_.links.size(), 2U);
  const HubSettings::Link& link = hub_.links[0];
  EXPECT_EQ(link.to, 2U);
  EXPECT_EQ(link.link.delay_samples, 7U);
  EXPECT_EQ(link.link.gain_db, -3.5F);
  EXPECT_EQ(link.link.cfo_hz, -200.0F);
  EXPECT_EQ(link.link.noise_dbfs, -55.0F);
  EXPECT_EQ(link.link.tdl_profile, 2);
  EXPECT_EQ(link.link.doppler_hz, 100.0F);
  EXPECT_EQ(link.link.erase_probability, 0.1F);
  EXPECT_EQ(link.link.erase_samples, 11'520U);
  EXPECT_TRUE(std::isinf(hub_.links[1].link.noise_dbfs));  // no noise unless it is given
}

}  // namespace
}  // namespace gstack::radio
