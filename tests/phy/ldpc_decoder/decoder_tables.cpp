// The tables of phy.md 5.3 for the decoder of src/phy/ldpc/cpu, made with the measuring programs of
// tests/bench/ldpc. Without a pool of workers the decoder runs in the measuring thread.
//
//   ldpc_decoder_tables bler [<first SNR> <step> <last SNR>]
//   ldpc_decoder_tables cycles <P CPUs, comma separated, or -> <E CPUs or -> [<quantile>]
//   ldpc_decoder_tables ratio <CPU>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <random>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tests/bench/ldpc/bler.h"
#include "tests/bench/ldpc/cycles.h"
#include "tests/bench/ldpc/decoders.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"

namespace gstack::phy {
namespace {

class Decoder final : public LdpcDecoder {
 public:
  [[nodiscard]] bool submit(LdpcJob& job) noexcept override { return stepped_->submit(job); }
  [[nodiscard]] bool fits(std::span<const UlPlanSlot> slots, bool alone) const noexcept override {
    return stepped_->fits(slots, alone);
  }

 private:
  mutable test::SteppedDecoder stepped_;
};

constexpr bench::DecoderEntry kDecoder{
    .name = "cpu",
    .description = "src/phy/ldpc/cpu",
    .stops_early = true,
    .own_threads = false,
    .make = [](int) -> std::unique_ptr<LdpcDecoder> { return std::make_unique<Decoder>(); }};

void print_bler(std::span<const std::string> args) {
  bench::BlerOptions options;
  options.decoder = &kDecoder;
  options.link.model = bench::LinkModel::Harq;
  options.snr_db = {1, 1.5, 2, 7, 7.5};
  if (args.size() == 3) {
    options.snr_db.clear();
    for (double snr = std::stod(args[0]); snr < std::stod(args[2]) + 1e-6;
         snr += std::stod(args[1])) {
      options.snr_db.push_back(snr);
    }
  }
  std::printf("%s\n", bench::bler_tables(bench::measure_bler(options), 8, 4).c_str());
}

std::vector<int> cpu_list(const std::string& text) {
  std::vector<int> cpus;
  std::istringstream stream(text == "-" ? "" : text);
  for (std::string cpu; std::getline(stream, cpu, ',');) {
    cpus.push_back(std::stoi(cpu));
  }
  return cpus;
}

// The decoder next to the trial decoder behind phy.md 5.3; thousand cycles, slowest CPU of a class.
void print_cycles(std::span<const std::string> args) {
  std::vector<int> cpus = cpu_list(args[0]);
  const size_t p_cpus = cpus.size();
  const std::vector<int> e_cpus = cpu_list(args[1]);
  cpus.insert(cpus.end(), e_cpus.begin(), e_cpus.end());
  std::vector<bench::CyclesPoint> points;
  for (size_t transmissions = 1; transmissions <= 4; ++transmissions) {
    bench::LinkOptions link;
    link.sent_bits = 8832;
    const uint64_t rows = bench::Link(link, transmissions, 0).format().active_rows;
    for (const uint8_t iterations : {uint8_t{8}, uint8_t{7}, uint8_t{6}, uint8_t{5}, uint8_t{4}}) {
      points.push_back({link.code, rows, iterations});
    }
  }
  std::printf("rows iterations   P: this  trial   E: this  trial\n");
  std::vector<std::vector<std::vector<double>>> cycles;
  for (const bench::DecoderEntry* decoder : {&kDecoder, &bench::find_decoder("trial-late-crc")}) {
    bench::CyclesOptions options;
    options.decoder = decoder;
    options.workers = cpus;
    options.blocks = 40;
    options.quantile = args.size() > 2 ? std::stod(args[2]) : 0.5;
    cycles.push_back(bench::measure_cycles(options, points));
  }
  for (size_t i = 0; i < points.size(); ++i) {
    const auto slowest = [&](size_t decoder, size_t begin, size_t end) {
      const std::vector<double>& of_cpu = cycles[decoder][i];
      double value = 0;
      for (size_t cpu = begin; cpu < end; ++cpu) {
        value = std::max(value, of_cpu[cpu] / 1000);
      }
      return value;
    };
    std::printf("%4d %10d %10.1f %6.1f %10.1f %6.1f\n", std::popcount(points[i].rows),
                points[i].iterations, slowest(0, 0, p_cpus), slowest(1, 0, p_cpus),
                slowest(0, p_cpus, cpus.size()), slowest(1, p_cpus, cpus.size()));
  }
}

// r_i of phy.md 5.4 next to the real duration of the same blocks, both relative to a model that is
// 1.2 times as fast as this CPU was before. Other programs may slow both down in the meantime, so
// it is their quotient that has to be 1.
void print_ratio(int cpu) {
  constexpr float kSlowdown = 1.2F;
  constexpr size_t kBlocks = kMaxLdpcJobs;  // in the queue, so that the worker never waits
  const std::array<WorkerSpec, 1> workers = {
      {{.cpu = static_cast<uint8_t>(cpu), .core = CoreClass::P, .khz = 2'000'000}}};
  std::array<rt::ThreadSpec, 1> threads;
  threads[0].name = "ldpc/0";
  threads[0].cpus.set(static_cast<size_t>(cpu));
  const SlotClock clock(SlotClock::Mode::realtime, 23'040'000, 11'520, 0);
  auto pool = WorkerPool::create(workers, threads, clock);
  if (!pool) {
    throw std::runtime_error(pool.error().message);
  }
  LdpcCosts costs = CpuLdpcDecoder::create("", *pool.value(), workers, clock).value()->costs();
  for (auto& graph : costs.p.cost) {
    for (LdpcCostModel::Cost& cost : graph) {
      for (LdpcCostModel::Fit* fit : {&cost.it4, &cost.it8}) {
        *fit = {fit->core / kSlowdown, fit->per_row / kSlowdown, fit->per_edge / kSlowdown};
      }
    }
  }
  const LdpcSegmentation code = test::code_of(1, 384, 0, CbCrc::Crc24B);
  test::SoftBuffer noise(code);
  std::minstd_rand random(1);
  std::generate(noise.llr.begin(), noise.llr.end(),
                [&] { return static_cast<int8_t>(static_cast<int>(random() % 41) - 20); });
  std::vector<uint8_t> bits(code.out_bits / size_t{8});
  InlineExecutor at_once;
  std::printf("rows iterations   real      r   r / real\n");
  for (size_t transmissions = 1; transmissions <= 4; ++transmissions) {
    bench::LinkOptions link;
    link.sent_bits = 8832;
    const uint64_t rows = bench::Link(link, transmissions, 0).format().active_rows;
    for (const uint8_t iterations : {uint8_t{3}, uint8_t{4}, uint8_t{8}}) {
      CpuLdpcDecoder decoder(*pool.value(), workers, clock, costs);
      const double model_ns = costs.p.cycles(1, lifting_index(384), rows, iterations) / 2.0;
      std::vector<double> real;
      std::vector<double> learned;
      std::vector<double> quotient;
      for (int batch = 0; batch < 10; ++batch) {
        std::array<LdpcJob, kBlocks> jobs{};
        std::array<std::pair<int64_t, double>, kBlocks> ends{};  // written by the worker
        std::atomic<size_t> done{0};
        for (LdpcJob& job : jobs) {
          test::describe(code, rows, job);
          job.deadline_ns = UINT64_MAX;
          job.cancel.store(false);
          job.iteration_limit.store(iterations);
          job.cbs_left.store(1);
          job.cbs.push_back({noise.llr.data(), bits.data(), CbStatus::NotDecoded, 0});
          job.completion = &at_once;
          job.on_done = [&ends, &done, &clock, &decoder](uint32_t) noexcept {
            const size_t block = done.load(std::memory_order_relaxed);
            ends.at(block) = {clock.now_ns(), decoder.cycle_ratio(0)};
            done.store(block + 1, std::memory_order_release);
          };
          if (!decoder.submit(job)) {
            throw std::runtime_error("refused");
          }
        }
        while (done.load(std::memory_order_acquire) != kBlocks) {
          // A waiting loop could share the core.
          std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        for (size_t block = 1; block < kBlocks; ++block) {
          real.push_back(static_cast<double>(ends[block].first - ends[block - 1].first) / model_ns);
          learned.push_back(ends[block].second);
          quotient.push_back(learned.back() / real.back());
        }
      }
      const auto median = [](std::vector<double>& values) {
        const auto middle = values.begin() + static_cast<ptrdiff_t>(values.size() / 2);
        std::nth_element(values.begin(), middle, values.end());
        return *middle;
      };
      std::printf("%4d %10d %6.3f %6.3f %10.3f\n", std::popcount(rows), iterations, median(real),
                  median(learned), median(quotient));
    }
  }
}

int run(std::span<const std::string> args) {
  try {
    if (!args.empty() && args[0] == "bler") {
      print_bler(args.subspan(1));
      return 0;
    }
    if (args.size() >= 3 && args[0] == "cycles") {
      print_cycles(args.subspan(1));
      return 0;
    }
    if (args.size() == 2 && args[0] == "ratio") {
      print_ratio(std::stoi(args[1]));
      return 0;
    }
    throw std::invalid_argument("bler, cycles or ratio; see the head of the source file");
  } catch (const std::exception& error) {
    std::fprintf(stderr, "ldpc_decoder_tables: %s\n", error.what());
    return 2;
  }
}

}  // namespace
}  // namespace gstack::phy

int main(int argc, char** argv) {
  return gstack::phy::run(std::vector<std::string>(argv + 1, argv + argc));
}
