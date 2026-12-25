// An AM entity against a peer that sends anything at any time. The input is a list of steps. With
// little data the auditor of tests/ran/rlc checks every step against TS 38.322; with much data the
// entity runs into its limits, and the sanitizers, the assertions and the buffer pools watch it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "common/types.h"
#include "ran/rlc/rlc_factory.h"
#include "tests/ran/rlc/am_auditor.h"

namespace {

using namespace gstack;
using namespace gstack::ran;

class Input {
 public:
  explicit Input(std::span<const uint8_t> bytes) : bytes_(bytes) {}
  bool empty() const { return bytes_.empty(); }
  uint32_t byte() {
    if (bytes_.empty()) {
      return 0;
    }
    const uint8_t value = bytes_[0];
    bytes_ = bytes_.subspan(1);
    return value;
  }
  std::span<const uint8_t> bytes(size_t n) {
    n = std::min(n, bytes_.size());
    const std::span<const uint8_t> part = bytes_.first(n);
    bytes_ = bytes_.subspan(n);
    return part;
  }

 private:
  std::span<const uint8_t> bytes_;
};

class Pool {
 public:
  Pool(uint32_t block_bytes, uint32_t count)
      : memory_(BufferPool::required_bytes(block_bytes, count)),
        pool_(std::move(BufferPool::create("fuzz", block_bytes, count, memory_).value())) {
    pool_->bind_owner();
  }
  BufferPool& operator*() { return *pool_; }
  BufferPool* operator->() { return pool_.get(); }

 private:
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

class Sink final : public IRlcSink {
 public:
  bool on_sdu(const RlcRxSdu& sdu) noexcept override {
    if (refuse_sdu) {
      return false;
    }
    const BufferPtr data = BufferPtr::adopt(sdu.sdu);
    GSTACK_ASSERT(!data.bytes().empty());
    return true;
  }
  bool on_status(const RlcStatus& status) noexcept override {
    if (refuse_status) {
      return false;
    }
    if (status.type == RlcStatus::Type::Delivered) {
      GSTACK_ASSERT(!delivered || status.value > *delivered);
      delivered = status.value;
    }
    return true;
  }
  void on_max_retx(const BearerId&) noexcept override {}

  bool refuse_sdu = false, refuse_status = false;
  std::optional<uint32_t> delivered;
};

RlcConfig make_config(uint32_t choice) {
  const bool long_sn = (choice & 1) != 0;
  return {.mode = RlcConfig::Mode::Am,
          .sn_bits = static_cast<uint8_t>(long_sn ? 18 : 12),
          .t_poll_retransmit_ms = 5,
          .poll_pdu = (choice & 2) != 0 ? kInf16 : uint16_t{4},
          .poll_byte = (choice & 4) != 0 ? kInf32 : 100,
          .max_retx_threshold = 4,
          .t_reassembly_ms = 3,
          .t_status_prohibit_ms = static_cast<uint16_t>((choice & 8) != 0 ? 4 : 0),
          .discard_ms = kInf16};
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  constexpr BearerId kBearer{{UeIndex{0}, 0}, 4, 0};
  constexpr uint32_t kWindow = 64, kSdus = 200;
  Input input({data, size});
  const uint32_t choice = input.byte();
  const RlcConfig config = make_config(choice);
  const bool audited = (choice & 0x10) != 0;
  // The auditor wants a block for each of the 64 SDUs that may come in parts.
  static Pool dl(256, kSdus), ul(2304, 4), small(2304, 128), few_small(2304, 6), large(9344, 128),
      few_large(9344, 2);

  Sink sink;
  AmAuditor auditor(config, kWindow, 9344, sink);
  RlcFactory factory({.entities = 1,
                      .am_window = kWindow,
                      .dl_sdus = kSdus,
                      .assembly_blocks = audited ? 128U : 6U,
                      .assembly_large_blocks = audited ? 128U : 2U},
                     audited ? *small : *few_small, audited ? *large : *few_large);
  IRlcEntity* rlc = factory.open(kBearer, config, audited ? static_cast<IRlcSink&>(auditor) : sink);
  if (audited) {
    auditor.attach(rlc);
    rlc = &auditor;
  }

  SlotPoint slot = slot_point(kSlotPointPeriod - 100);
  uint32_t pdcp_sn = 0, pushed_bytes = 0;
  uint16_t epoch = 0;
  std::array<uint8_t, 2000> out{};
  while (!input.empty()) {
    const uint32_t step = input.byte();
    const uint32_t value = step >> 3;
    switch (step & 7) {
      case 0: {  // DL SDU
        const uint32_t bytes = value + 1;
        // 250 bytes make at most 125 parts for retransmission; the auditor knows no limit there.
        if (audited && pushed_bytes + bytes > 250) {
          break;
        }
        BufferPtr block = dl->try_acquire();
        if (block) {
          block.set_window(1, bytes);
          std::memset(block.bytes().data(), static_cast<int>(pdcp_sn), bytes);
          pushed_bytes += bytes;
          rlc->push_sdu({.bearer = {kBearer.ue, kBearer.lcid, epoch},
                         .sdu = block.release(),
                         .pdcp_sn = pdcp_sn++,
                         .arrival_us = 0});
        }
        break;
      }
      case 1:  // transmission opportunity
      case 2: {
        const size_t room = (step & 7) == 1 ? value : value * 64;
        const uint32_t pending = rlc->pending_bytes(slot);
        const size_t pulled = rlc->pull_pdu(std::span(out).first(room), slot);
        GSTACK_ASSERT(pulled <= room && (pulled == 0 || pending != 0));
        break;
      }
      case 3:  // PDU of the peer
      case 4: {
        const auto bytes = input.bytes((step & 7) == 3 ? value : input.byte());
        BufferPtr block = ul->try_acquire();
        std::copy(bytes.begin(), bytes.end(), block.bytes().begin());
        rlc->on_pdu(BufferView(block, 0, static_cast<uint32_t>(bytes.size())), slot);
        break;
      }
      case 5:
        for (uint32_t i = 0; i <= value; ++i) {
          slot = slot + 1;
          rlc->tick(slot);
        }
        break;
      case 6:
        sink.refuse_sdu = (value & 1) != 0;
        sink.refuse_status = (value & 2) != 0;
        break;
      default:
        if (value == 0) {
          rlc->reestablish(++epoch);
          pushed_bytes = 0;
          sink.delivered.reset();
        }
        rlc->head_arrival_us();
        break;
    }
  }
  return 0;
}
