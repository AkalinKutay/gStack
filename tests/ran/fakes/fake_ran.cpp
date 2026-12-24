#include "tests/ran/fakes/fake_ran.h"

#include <algorithm>
#include <utility>

namespace gstack::ran::fakes {

FakeRan::FakeRan(uint32_t blocks)
    : memory_(BufferPool::required_bytes(kBlockBytes, blocks)),
      pool_(std::move(BufferPool::create("fakes", kBlockBytes, blocks, memory_).value())) {
  pool_->bind_owner();
}

void FakeRan::record(std::string_view call) {
  GSTACK_ASSERT(std::this_thread::get_id() == thread_ && "the fakes belong to one thread");
  if (recording_) {
    calls.emplace_back(call);
  }
}

BufferPtr FakeRan::buffer(std::span<const uint8_t> bytes, uint32_t headroom) {
  BufferPtr buffer = pool_->try_acquire();
  GSTACK_ASSERT(buffer && "the fakes have no block left: rights are not given back");
  buffer.set_window(headroom, static_cast<uint32_t>(bytes.size()));
  std::copy(bytes.begin(), bytes.end(), buffer.bytes().begin());
  return buffer;
}

void CommandOrder::add(UeKey ue, uint16_t epoch, uint32_t seq, bool first) {
  Written& written = epochs_[{ue.index, ue.generation, epoch}];
  if (first) {
    written.last_first = std::max(written.last_first.value_or(seq), seq);
  } else {
    written.first_second = std::min(written.first_second.value_or(seq), seq);
  }
  GSTACK_ASSERT((!written.last_first || !written.first_second ||
                 *written.last_first < *written.first_second) &&
                "the commands of an epoch were written in the wrong order (9.5)");
}

void BearerModes::add(UeKey ue, DrbId drb, uint16_t epoch, bool rlc_am) {
  const auto [mode, first] = rlc_am_.try_emplace({ue.index, ue.generation, drb, epoch}, rlc_am);
  GSTACK_ASSERT((first || mode->second == rlc_am) && "RLC and PDCP do not agree on the RLC mode");
}

void Faults::fail(size_t count, size_t skip) {
  plan_.insert(plan_.end(), skip, false);
  plan_.insert(plan_.end(), count, true);
}

bool Faults::next() {
  if (plan_.empty()) {
    return false;
  }
  const bool fails = plan_.front();
  plan_.pop_front();
  return fails;
}

void drop(const L2Command& command) {
  using Type = L2Command::Type;
  if (command.type == Type::SetSystemInfo) {
    BufferPtr::adopt(command.system_info.sdu);
  } else if (command.type == Type::Page) {
    BufferPtr::adopt(command.page.pcch);
  } else if (command.type == Type::CcchResponse) {
    BufferPtr::adopt(command.ccch.sdu);
  }
}

Rings::~Rings() {
  RlcSdu dl{};
  while (dl_sdu.try_pop(dl) || dl_srb.try_pop(dl)) {
    BufferPtr::adopt(dl.sdu);
  }
  RlcRxSdu ul{};
  while (ul_sdu.try_pop(ul) || ul_srb.try_pop(ul)) {
    BufferPtr::adopt(ul.sdu);
  }
  L2Command command{};
  while (l2_cmd.try_pop(command)) {
    drop(command);
  }
  L2Event event{};
  while (l2_evt.try_pop(event)) {
    if (event.type == L2Event::Type::UlCcch) {
      BufferPtr::adopt(event.ul_ccch.sdu);
    }
  }
}

std::vector<uint8_t> copy_of(std::span<const uint8_t> bytes) {
  return {bytes.begin(), bytes.end()};
}

}  // namespace gstack::ran::fakes
