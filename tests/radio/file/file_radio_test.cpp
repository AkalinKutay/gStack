#include <gtest/gtest.h>
#include <sched.h>
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "common/rt/guard.h"
#include "radio/api/air_time.h"
#include "radio/api/radio.h"
#include "radio/file/recorder.h"
#include "radio/file/sigmf.h"
#include "tests/common/rt_guard/require.h"
#include "tests/radio/loopback/signals.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::radio {
namespace {

using Mode = SlotClock::Mode;

constexpr uint32_t kRate = 2'000'000;
constexpr int64_t kSlot = 1000, kPacket = 500;

class FileRadioTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name = testing::TempDir() + "gstack_file_XXXXXX";
    ASSERT_NE(mkdtemp(name.data()), nullptr);
    dir_ = name;
    config_.sample_rate_hz = kRate;
    config_.slot_samples = kSlot;
    config_.samples_per_packet = kPacket;
    config_.tx_freq_hz = 3'489'420'000;
  }
  void TearDown() override {
    radio_.reset();
    std::filesystem::remove_all(dir_);
  }

  void record(std::span<const cs16> samples, const std::string& captures) {
    std::ofstream data(dir_ + "/rx.sigmf-data", std::ios::binary);
    data.write(reinterpret_cast<const char*>(samples.data()),
               static_cast<std::streamsize>(samples.size_bytes()));
    std::ofstream(dir_ + "/rx.sigmf-meta")
        << R"({"global": {"core:datatype": "ci16_le", "core:version": "1.2.6"}, "captures": [)"
        << captures << "]}";
  }

  std::string open(Mode mode, bool rx, bool tx) {
    RadioEnv env;
    env.time = mode;
    if (rx) env.rx_path = dir_ + "/rx.sigmf-meta";
    if (tx) env.tx_path = dir_ + "/tx.sigmf-meta";
    radio_ = make_radio("file", env).value();
    const Result<RadioCaps> caps = radio_->open(config_);
    if (!caps) return caps.error().message;
    EXPECT_EQ(caps.value().realtime, mode == Mode::realtime);
    EXPECT_EQ(caps.value().rx_packet_samples, kPacket);
    return "";
  }

  TxStatus send(SampleTime time, std::span<const cs16> samples, bool active = true) {
    const auto size = static_cast<uint32_t>(samples.size());
    const rt::RtScope scope;
    return radio_->transmit(
        {time, samples, {{{0, size}, {}}}, static_cast<uint8_t>(active ? 1 : 0), false});
  }
  RxResult receive(int64_t deadline_ns = int64_t{1} << 62) {
    packet_.assign(kPacket, cs16{1, 2});
    const rt::RtScope scope;
    return radio_->receive(packet_, deadline_ns);
  }

  std::string dir_;
  RadioConfig config_;
  std::unique_ptr<Radio> radio_;
  std::vector<cs16> packet_;
};

TEST_F(FileRadioTest, PlaysARecordingWithItsGaps) {
  // 1250 samples, 600 lost ones, and 700 more: the stream is 2550 samples long.
  const std::vector<cs16> x = white_samples(1950, 1000, 1);
  record(x, R"({"core:sample_start": 0, "core:global_index": 40},
               {"core:sample_start": 1250, "core:global_index": 1890})");
  ASSERT_EQ(open(Mode::stepped, true, false), "");
  ASSERT_TRUE(radio_->start(-300));
  EXPECT_EQ(send(0, std::vector<cs16>(10'000), false), TxStatus::ok);
  const std::vector<uint32_t> lost = {0, 0, 250, 350, 0, 450};
  for (size_t p = 0; p < lost.size(); ++p) {
    const RxResult r = receive();
    EXPECT_EQ(r.status, lost[p] == 0 ? RxStatus::ok : RxStatus::gap) << p;
    EXPECT_EQ(r.time, -300 + static_cast<SampleTime>(p * kPacket));
    EXPECT_EQ(r.lost_samples, lost[p]) << p;
    for (size_t k = 0; k < kPacket; ++k) {
      const size_t at = p * kPacket + k;
      const cs16 expected = at < 1250 ? x[at] : at < 1850 || at >= 2550 ? cs16{} : x[at - 600];
      ASSERT_EQ(packet_[k], expected) << at;
    }
  }
  EXPECT_EQ(receive().status, RxStatus::stopped);  // the end of the recording
  EXPECT_EQ(packet_, std::vector<cs16>(kPacket, cs16{1, 2}));
}

TEST_F(FileRadioTest, SteppedReceiverWaitsForItsTransmitter) {
  record(white_samples(5000, 1000, 1), "");
  ASSERT_EQ(open(Mode::stepped, true, false), "");
  ASSERT_TRUE(radio_->start(0));
  std::atomic<bool> done{false};
  RxResult result{};
  std::thread receiver([&] {
    std::vector<cs16> samples(kPacket);
    result = radio_->receive(samples, 0);
    done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  EXPECT_FALSE(done);
  EXPECT_EQ(send(0, std::vector<cs16>(kSlot), false), TxStatus::ok);
  receiver.join();
  EXPECT_EQ(result.status, RxStatus::ok);

  std::thread waiting([&] {
    std::vector<cs16> samples(2 * kSlot);
    result = radio_->receive(samples, 0);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  radio_->stop();
  waiting.join();
  EXPECT_EQ(result.status, RxStatus::stopped);
}

TEST_F(FileRadioTest, RecordsWhatIsOnAir) {
  ASSERT_EQ(open(Mode::stepped, false, true), "");
  ASSERT_TRUE(radio_->start(-300));
  const std::vector<cs16> x = white_samples(3 * kSlot, 1000, 2);
  const std::span<const cs16> all(x);
  // The part before time 0 has no place in a recording. Slot 1 is silent, slot 2 has two ranges.
  EXPECT_EQ(send(-300, all.first(300 + kSlot)), TxStatus::ok);
  EXPECT_EQ(send(kSlot, all.first(kSlot), false), TxStatus::ok);
  EXPECT_EQ(radio_->transmit({2 * kSlot, all.first(kSlot), {{{10, 20}, {900, 1000}}}, 2, false}),
            TxStatus::ok);
  EXPECT_EQ(send(1500, all.first(kSlot)), TxStatus::late);  // sent already
  // Much later, and silent at its end.
  EXPECT_EQ(radio_->transmit({3'000'000, all.first(kSlot), {{{0, 1}, {}}}, 1, false}),
            TxStatus::ok);
  EXPECT_FALSE(std::filesystem::exists(dir_ + "/tx.sigmf-meta"));
  EXPECT_EQ(receive().status, RxStatus::ok);  // no rx recording: silence
  EXPECT_EQ(packet_, std::vector<cs16>(kPacket));
  radio_->stop();

  const Recording recording = Recording::open(dir_ + "/tx", kRate, false).value();
  ASSERT_EQ(recording.segments().size(), 1U);
  EXPECT_EQ(recording.segments()[0].time, 0);
  ASSERT_EQ(recording.samples().size(), 3'001'000U);
  for (size_t t = 0; t < recording.samples().size(); ++t) {
    cs16 expected{};
    if (t < kSlot) expected = x[300 + t];
    if (t >= 2010 && t < 2020) expected = x[t - 2000];
    if (t >= 2900 && t < 3000) expected = x[t - 2000];
    if (t == 3'000'000) expected = x[0];
    ASSERT_EQ(recording.samples()[t], expected) << t;
  }
}

TEST_F(FileRadioTest, RecordingGoesOnAfterARestart) {
  ASSERT_EQ(open(Mode::stepped, false, true), "");
  const std::vector<cs16> x = white_samples(kSlot, 1000, 3);
  ASSERT_TRUE(radio_->start(0));
  EXPECT_EQ(send(2 * kSlot, x), TxStatus::ok);
  radio_->stop();
  EXPECT_EQ(send(3 * kSlot, x), TxStatus::stopped);
  ASSERT_TRUE(radio_->open(config_));
  ASSERT_TRUE(radio_->start(4 * kSlot));
  EXPECT_EQ(send(5 * kSlot, x), TxStatus::ok);
  radio_.reset();
  const Recording recording = Recording::open(dir_ + "/tx", kRate, false).value();
  EXPECT_EQ(recording.segments()[0].time, 2 * kSlot);
  ASSERT_EQ(recording.samples().size(), 4 * kSlot);
  EXPECT_TRUE(std::equal(x.begin(), x.end(), recording.samples().begin()));
  EXPECT_TRUE(std::equal(x.begin(), x.end(), recording.samples().begin() + 3 * kSlot));
}

// 100 slots of 0.5 ms. A slot that a busy machine sends too late is silent in the recording and
// nothing else. Nobody calls wait_event(): the driver writes the file with a thread of its own.
TEST_F(FileRadioTest, RealtimeRecordingIsWrittenWithoutTheCaller) {
  constexpr int64_t kSlots = 100, kAhead = 40;
  const std::vector<cs16> x = white_samples(kSlot * kSlots, 1000, 4);
  record(x, "");
  ASSERT_EQ(open(Mode::realtime, true, true), "");
  const int64_t before = monotonic_ns();
  ASSERT_TRUE(radio_->start(0));
  std::vector<TxStatus> sent;
  std::thread sender([&] {
    for (int64_t n = kAhead; n < kSlots; ++n) {
      sent.push_back(send(n * kSlot, std::span(x).subspan(static_cast<size_t>(n * kSlot), kSlot)));
    }
  });
  for (int64_t p = 0; p < 2 * kSlots; ++p) {
    const RxResult r = receive();
    ASSERT_EQ(r.status, RxStatus::ok);
    ASSERT_EQ(r.time, p * kPacket);
    ASSERT_GE(monotonic_ns(), before + 1'000'000 + (p + 1) * 250'000);
    ASSERT_TRUE(std::equal(packet_.begin(), packet_.end(), x.begin() + p * kPacket));
  }
  sender.join();
  radio_->stop();

  const Recording recording = Recording::open(dir_ + "/tx", kRate, true).value();
  EXPECT_EQ(recording.segments()[0].time, kAhead * kSlot);
  ASSERT_EQ(recording.samples().size(), static_cast<size_t>((kSlots - kAhead) * kSlot));
  for (size_t n = 0; n < sent.size(); ++n) {
    const std::span<const cs16> slot = recording.samples().subspan(n * kSlot, kSlot);
    const auto expected = x.begin() + (static_cast<int64_t>(n) + kAhead) * kSlot;
    if (sent[n] == TxStatus::ok) {
      EXPECT_TRUE(std::equal(slot.begin(), slot.end(), expected)) << n;
    } else {
      EXPECT_EQ(sent[n], TxStatus::late);
      EXPECT_EQ(energy(slot), 0) << n;
    }
  }
}

TEST_F(FileRadioTest, RealtimeKeepsDeadlinesAndSampleTime) {
  record(white_samples(2'000'000, 1000, 5), "");
  ASSERT_EQ(open(Mode::realtime, true, false), "");
  ASSERT_TRUE(radio_->start(0));
  EXPECT_EQ(receive().status, RxStatus::ok);
  std::vector<cs16> long_read(1'500'000, cs16{1, 2});  // complete in 750 ms only
  EXPECT_EQ(radio_->receive(long_read, monotonic_ns()).status, RxStatus::timeout);
  EXPECT_EQ(std::count(long_read.begin(), long_read.end(), cs16{1, 2}), 1'500'000);
  EXPECT_EQ(send(0, std::vector<cs16>(kSlot)), TxStatus::late);
  radio_->stop();
  ASSERT_TRUE(radio_->start(0));
  const RxResult r = receive();
  EXPECT_EQ(r.status, RxStatus::restarted);
  EXPECT_GT(r.time, 0);
  EXPECT_EQ(r.time % kSlot, 0);
  const RxResult first = receive();
  EXPECT_EQ(first.time, r.time);
}

TEST_F(FileRadioTest, WriterRunsWithoutPriorityUntilStop) {
  const auto writers = [] {  // policies of the threads with this name (proc(5): stat, field 41)
    std::vector<int> policies;
    for (const auto& task : std::filesystem::directory_iterator("/proc/self/task")) {
      std::ifstream file(task.path() / "stat");
      std::string stat;
      std::getline(file, stat);
      if (stat.find("(file-writer)") == std::string::npos) continue;
      std::istringstream fields(stat.substr(stat.rfind(')') + 1));
      std::string field;
      for (int k = 3; k <= 41; ++k) fields >> field;
      policies.push_back(std::stoi(field));
    }
    return policies;
  };
  ASSERT_EQ(open(Mode::realtime, false, true), "");
  EXPECT_TRUE(writers().empty());
  ASSERT_TRUE(radio_->start(0));
  EXPECT_EQ(writers(), std::vector<int>{SCHED_OTHER});
  RadioEvent event{};
  const int64_t before = monotonic_ns();
  EXPECT_FALSE(radio_->wait_event(event, 20));
  EXPECT_GE(monotonic_ns(), before + 20'000'000);
  radio_->stop();
  // pthread_join() returns a moment before the kernel takes the thread out of /proc.
  while (!writers().empty()) std::this_thread::yield();
}

TEST_F(FileRadioTest, FullDiskIsADeviceError) {
  // /dev/full accepts to be opened and fails every write.
  std::filesystem::create_symlink("/dev/full", dir_ + "/tx.sigmf-data");
  std::ofstream(dir_ + "/tx.sigmf-meta") << "{}";  // of an older recording
  ASSERT_EQ(open(Mode::stepped, false, true), "");
  ASSERT_TRUE(radio_->start(0));
  EXPECT_EQ(send(0, white_samples(kSlot, 1000, 6)), TxStatus::ok);
  EXPECT_EQ(send(kSlot, white_samples(kSlot, 1000, 6)), TxStatus::device_error);
  radio_->stop();
  EXPECT_FALSE(std::filesystem::exists(dir_ + "/tx.sigmf-meta"));
}

TEST_F(FileRadioTest, RejectsBadSettings) {
  EXPECT_NE(open(Mode::stepped, false, false), "");
  EXPECT_NE(open(Mode::stepped, true, false), "");  // no such recording
  // The same recording under two names: it must survive.
  record(white_samples(100, 1000, 7), "");
  RadioEnv env;
  env.rx_path = dir_ + "/rx.sigmf-data";
  env.tx_path = dir_ + "/./rx";
  const Result<RadioCaps> caps = make_radio("file", env).value()->open(config_);
  ASSERT_FALSE(caps);
  EXPECT_EQ(caps.error().message, "file radio: rx and tx are the same recording");
  EXPECT_EQ(std::filesystem::file_size(dir_ + "/rx.sigmf-data"), 400U);
  config_.samples_per_packet = 300;
  EXPECT_NE(open(Mode::stepped, false, true), "");
  EXPECT_FALSE(radio_->start(0));
}

// Nobody drains here, as if the disk stood still: the ring takes 2^21 samples and no more.
TEST_F(FileRadioTest, RecordingWithAGapIsNeverCompleted) {
  const std::string base = dir_ + "/slow";
  const auto exists = [&] { return std::filesystem::exists(base + ".sigmf-meta"); };
  const std::vector<cs16> x(Recorder::kSamples / 2, cs16{7, 7});
  const auto half = static_cast<SampleTime>(x.size());
  Recorder recorder;
  ASSERT_TRUE(recorder.open(base, kRate, 0));
  bool fits = false, failed_early = true, one_more = true;
  {
    const rt::RtScope scope;
    recorder.cover(0, 2 * half + 1);
    fits = recorder.append(0, x) && recorder.append(half, x);
    failed_early = recorder.failed();
    one_more = recorder.append(2 * half, std::span(x).first(1));
  }
  EXPECT_TRUE(fits);
  EXPECT_FALSE(failed_early);
  EXPECT_FALSE(one_more);
  EXPECT_TRUE(recorder.failed());
  recorder.drain();  // too late: there is a hole that nobody will fill
  EXPECT_TRUE(recorder.failed());
  EXPECT_FALSE(recorder.finish());
  EXPECT_FALSE(exists());

  Recorder complete;
  ASSERT_TRUE(complete.open(base, kRate, 0));
  complete.cover(0, 2 * half);
  EXPECT_TRUE(complete.append(0, x));
  EXPECT_TRUE(complete.append(half, x));
  EXPECT_TRUE(complete.finish());
  EXPECT_TRUE(exists());
}

}  // namespace
}  // namespace gstack::radio
