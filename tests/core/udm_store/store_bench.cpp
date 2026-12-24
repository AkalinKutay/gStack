#include <benchmark/benchmark.h>

#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include "core/udm/store/write_lock.h"
#include "tests/core/udm_store/support.h"

// What a registration costs in the store (core-network.md 3.3): two reads and the write of the SQN,
// which waits for the disk.
namespace gstack::core {
namespace {

using testing::kSupi;
using testing::make_subscriber;
using testing::milenage_secrets;
using testing::StoreDirectory;

struct Fixture {
  explicit Fixture(int64_t subscribers) {
    GSTACK_ASSERT(store->add(make_subscriber(), milenage_secrets()));
    for (int64_t i = 1; i < subscribers; ++i) {
      const Supi supi{std::to_string(2'000'000'000'000 + i)};
      GSTACK_ASSERT(store->add(make_subscriber(supi), milenage_secrets()));
    }
  }
  const StoreDirectory directory;
  std::unique_ptr<SubscriberDatabase> store = directory.open();
};

void aka_record(benchmark::State& state) {
  const Fixture fixture(state.range(0));
  for (auto _ : state) {
    benchmark::DoNotOptimize(fixture.store->aka_record(kSupi, AuthApp::usim));
  }
}
BENCHMARK(aka_record)->Arg(1)->Arg(1000);

void subscriber(benchmark::State& state) {
  const Fixture fixture(state.range(0));
  for (auto _ : state) {
    benchmark::DoNotOptimize(fixture.store->subscriber(kSupi));
  }
}
BENCHMARK(subscriber)->Arg(1)->Arg(1000);

void write_sqn(benchmark::State& state) {
  const Fixture fixture(1);
  Sqn sqn = 0;
  for (auto _ : state) {
    GSTACK_ASSERT(fixture.store->write_sqn(kSupi, AuthApp::usim, sqn, sqn + 1));
    ++sqn;
  }
}
BENCHMARK(write_sqn)->UseRealTime()->MinTime(0.2);

// The part of write_sqn() that is the lock between processes.
void write_lock(benchmark::State& state) {
  const Fixture fixture(1);
  auto opened = store::WriteLock::open(fixture.directory.files().database);
  GSTACK_ASSERT(opened);
  const std::unique_ptr<store::WriteLock> lock = std::move(opened).value();
  for (auto _ : state) {
    benchmark::DoNotOptimize(lock->take(std::chrono::milliseconds(0)));
  }
}
BENCHMARK(write_lock);

void open_store(benchmark::State& state) {
  const Fixture fixture(state.range(0));
  for (auto _ : state) {
    benchmark::DoNotOptimize(SubscriberDatabase::open(fixture.directory.files()));
  }
}
BENCHMARK(open_store)->Arg(1)->Arg(1000)->Unit(benchmark::kMillisecond);

}  // namespace
}  // namespace gstack::core
