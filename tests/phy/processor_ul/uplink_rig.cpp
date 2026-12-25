#include "tests/phy/processor_ul/uplink_rig.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>

#include "common/rt/guard.h"
#include "tests/phy/backend/air.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::test {
namespace {

constexpr uint32_t kBlockBytes = 16'384;  // docs/phy.md 6.1

std::unique_ptr<BufferPool> make_pool(const char* name, uint32_t n_blocks,
                                      std::span<std::byte> memory) {
  Result<std::unique_ptr<BufferPool>> pool =
      BufferPool::create(name, kBlockBytes, n_blocks, memory);
  if (!pool) {
    throw std::runtime_error(pool.error().message);
  }
  return std::move(pool).value();
}

template <class Ring>
std::vector<PhyIndication> drain(Ring& ring) {
  std::vector<PhyIndication> result;
  for (PhyIndication indication{}; ring.try_pop(indication);) {
    result.push_back(indication);
  }
  return result;
}

}  // namespace

// --- DelayedDecoder ------------------------------------------------------------------------------

bool DelayedDecoder::submit(LdpcJob& job) noexcept {
  if (n_refused_ != 0) {
    --n_refused_;
    return false;
  }
  EXPECT_LT(jobs_.size(), kMaxLdpcJobs);
  EXPECT_FALSE(job.cbs.empty());
  EXPECT_EQ(job.cbs_left.load(), job.cbs.size());
  const rt::RtExemption exempt;
  jobs_.push_back(&job);
  return true;
}

bool DelayedDecoder::fits(std::span<const UlPlanSlot> slots, bool alone) const noexcept {
  const rt::RtExemption exempt;
  requests_.push_back({{slots.begin(), slots.end()}, alone, windows_});
  return !fits_ || fits_(slots, alone);
}

bool DelayedDecoder::finish(size_t index, size_t n_blocks) {
  LdpcJob& job = *jobs_.at(index);
  jobs_.erase(jobs_.begin() + static_cast<ptrdiff_t>(index));
  work_.base_graph = job.base_graph;
  work_.lifting_size = job.lifting_size;
  work_.n_cb = job.n_cb;
  work_.info_bits = job.info_bits;
  work_.filler_bits = job.filler_bits;
  work_.out_bits = job.out_bits;
  work_.active_rows = job.active_rows;
  work_.crc = job.crc;
  work_.deadline_ns = UINT64_MAX;
  work_.cancel.store(false);
  work_.iteration_limit.store(job.iteration_limit.load());
  work_.cbs = job.cbs;
  work_.cbs.resize(std::min(n_blocks, job.cbs.size()));
  work_.completion = &inline_;
  work_.on_done = [](uint32_t) noexcept {};
  if (!work_.cbs.empty() && !job.cancel.load()) {
    GSTACK_ASSERT(real_->submit(work_));
  }
  bool all_right = true;
  for (size_t i = 0; i < job.cbs.size(); ++i) {
    LdpcCodeBlock& block = job.cbs[i];
    const bool is_decoded = i < work_.cbs.size() && !job.cancel.load();
    block.status = is_decoded ? work_.cbs[i].status : CbStatus::NotDecoded;
    block.iterations = is_decoded ? work_.cbs[i].iterations : uint8_t{0};
    if (block.status != CbStatus::Ok) {  // what is there then is undefined
      std::fill_n(block.bits, job.out_bits / 8, uint8_t{0xA5});
      all_right = false;
    }
  }
  job.cbs_left.store(0);
  GSTACK_ASSERT(job.completion->execute(job.on_done, 0));
  return all_right;
}

// --- UlSurroundings ------------------------------------------------------------------------------

UlSurroundings::UlSurroundings(const ConfigRequest& cell, const RigOptions& options)
    : clock(options.clock, cell.sample_rate_hz, 15U * cell.fft_size, 0),
      rx_samples(size_t{kRingSlots} * 15 * cell.fft_size * cell.n_rx),
      tx_samples(size_t{kRingSlots} * 15 * cell.fft_size),
      options_(options),
      plan_(backend::make_test_plan()),
      context_(std::make_unique<CellContext>(cell)),
      tb_dl_memory_(BufferPool::required_bytes(kBlockBytes, 1)),
      tb_ul_memory_(BufferPool::required_bytes(kBlockBytes, options.tb_ul_blocks)),
      tb_dl_(make_pool("tb_dl", 1, tb_dl_memory_)),
      tb_ul_(make_pool("tb_ul", options.tb_ul_blocks, tb_ul_memory_)) {
  plan_.p.khz = 2'100'000;
  for (uint32_t i = 0; i < options.workers; ++i) {
    plan_.threads.push_back(plan_.threads.front());
    plan_.threads.back().name = "l1-worker/" + std::to_string(i);
  }
}

UlSurroundings::~UlSurroundings() {
  EXPECT_EQ(used_blocks(), 0U) << "blocks of tb_ul that L1 has not given back";
}

L1Options UlSurroundings::options() const noexcept {
  L1Options limits = backend::Bench::limits_of(cell());
  limits.threads = &plan_;
  limits.realtime = options_.realtime;
  if (options_.max_ue != 0) {
    limits.max_ue = options_.max_ue;
  }
  return limits;
}

L1Ports UlSurroundings::ports() noexcept {
  return {.phy_ctl = phy_ctl,
          .phy_dl = phy_dl,
          .phy_ul = phy_ul,
          .ind_rx = ind_rx,
          .ind_ul = ind_ul,
          .ind_dl = ind_dl,
          .rx_chunk = rx_chunk,
          .tx_slot = tx_slot,
          .rx_samples = rx_samples,
          .tx_samples = tx_samples,
          .tb_dl = *tb_dl_,
          .tb_ul = *tb_ul_,
          .clock = clock,
          .ran_slot = ran_slot,
          .radio_tx = radio_tx,
          .running = running};
}

void UlSurroundings::control(L1Control::Type type) {
  const bool is_config = type == L1Control::Type::Config;
  ASSERT_TRUE(
      rings.l1_ctl.try_push({.type = type, .context = is_config ? context_.get() : nullptr}));
}

std::vector<L1Control::Type> UlSurroundings::take_answers() {
  std::vector<L1Control::Type> answers;
  for (L1Control::Type type{}; rings.l1_ack.try_pop(type);) {
    answers.push_back(type);
  }
  return answers;
}

void UlSurroundings::set_time(int64_t slot, int64_t us) {
  const int64_t samples_per_ms = cell().sample_rate_hz / 1'000;
  clock.observe(slot_start_sample(slot, slot_samples()) + samples_per_ms * us / 1'000);
}

UlTtiRequest UlSurroundings::request(int64_t slot) {
  UlTtiRequest request{};
  request.slot = slot_point(slot);
  request.pusch_due = slot_point(slot + 5);  // docs/phy.md 5.4
  return request;
}

void UlSurroundings::write(const UlTtiRequest& request) { ASSERT_TRUE(phy_ul.try_push(request)); }

std::vector<PhyIndication> UlSurroundings::take_ul() { return drain(ind_ul); }
std::vector<PhyIndication> UlSurroundings::take_rx() { return drain(ind_rx); }

size_t UlSurroundings::used_blocks() const {
  const std::span<std::byte> memory = tb_ul_->memory();
  const size_t stride = memory.size() / options_.tb_ul_blocks;
  size_t used = 0;
  for (size_t i = 0; i < options_.tb_ul_blocks; ++i) {
    const auto* const block = std::launder(reinterpret_cast<BufferBlock*>(&memory[i * stride]));
    used += block->refs.load(std::memory_order_acquire) != 0 ? 1U : 0U;
  }
  return used;
}

void UlSurroundings::put_samples(int64_t slot, std::span<const cs16> samples) {
  ASSERT_EQ(samples.size(), size_t{slot_samples()} * cell().n_rx);
  static_cast<void>(rx_chunk.free_slots());  // docs/phy.md 6.5: the writer takes the place over
  std::ranges::copy(
      samples, rx_samples.begin() +
                   static_cast<ptrdiff_t>(static_cast<size_t>(slot) % kRingSlots * samples.size()));
}

void UlSurroundings::tell(int64_t slot, uint32_t first, uint32_t count, uint32_t lost) {
  ASSERT_TRUE(rx_chunk.try_push({.slot = slot_point(slot),
                                 .time = slot_start_sample(slot, slot_samples()) + first,
                                 .first_sample = first,
                                 .count = count,
                                 .lost = lost}));
}

// --- UplinkRig -----------------------------------------------------------------------------------

UplinkRig::UplinkRig(const ConfigRequest& cell, const RigOptions& options)
    : UlSurroundings(cell, options) {
  auto decoder = std::make_unique<DelayedDecoder>();
  decoder_ = decoder.get();
  Result<std::unique_ptr<CpuUplink>> uplink =
      CpuUplink::open(this->options(), ports(), rings, std::move(decoder));
  if (!uplink) {
    throw std::runtime_error(uplink.error().message);
  }
  uplink_ = std::move(uplink).value();
}

UplinkRig::~UplinkRig() {
  EXPECT_TRUE(decoder_->jobs().empty()) << "the test has left jobs in the decoder";
}

void UplinkRig::start() {
  for (const L1Control::Type type : {L1Control::Type::Config, L1Control::Type::Start}) {
    control(type);
    run();
    EXPECT_EQ(take_answers(), std::vector<L1Control::Type>{type});
  }
}

void UplinkRig::run() {
  const rt::RtScope scope;
  bool has_worked = true;
  while (has_worked) {
    has_worked = uplink_->serve_rx();
    has_worked = uplink_->serve_ul() || has_worked;
  }
}

// --- SlotSignal ----------------------------------------------------------------------------------

SlotSignal::SlotSignal(const ConfigRequest& cell)
    : carrier_(backend::carrier_of(cell)), sum_(carrier_.slot_samples()) {}

std::vector<cf32> SlotSignal::modulate(int64_t slot, const ResourceGrid& grid) const {
  backend::Grid copy(grid.n_rb());
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    for (size_t k = 0; k < copy.width(); ++k) {
      copy.at(l, k) = backend::cf64(grid.symbol(0, l)[k]);
    }
  }
  const std::vector<backend::cf64> samples =
      backend::modulate(carrier_, slot_point(slot).slot, copy);
  std::vector<cf32> result(samples.size());
  std::ranges::transform(samples, result.begin(), [](backend::cf64 x) { return cf32(x); });
  return result;
}

void SlotSignal::clear() { std::ranges::fill(sum_, cf32{}); }

void SlotSignal::add(std::span<const cf32> samples) {
  for (size_t i = 0; i < sum_.size(); ++i) {
    sum_[i] += samples[i];
  }
}

std::vector<cs16> SlotSignal::receive(double snr_db, uint64_t seed) const {
  // The noise of all fft_size subcarriers comes together in a sample.
  const double sigma = std::sqrt(carrier_.fft_size * std::pow(10, -snr_db / 10) / 2);
  std::mt19937_64 random(seed);
  std::normal_distribution<float> noise(0, static_cast<float>(sigma));
  const auto quantize = [](float x) {
    return static_cast<int16_t>(
        std::lrint(std::clamp(x * static_cast<float>(backend::kReAmplitude), -32'767.F, 32'767.F)));
  };
  std::vector<cs16> samples(sum_.size());
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = {quantize(sum_[i].real() + noise(random)),
                  quantize(sum_[i].imag() + noise(random))};
  }
  return samples;
}

}  // namespace gstack::phy::test
