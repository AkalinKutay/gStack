#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "common/time/slot_point.h"
#include "ran/api/interfaces.h"
#include "ran/rlc/rlc_factory.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/fakes/fake_rlc.h"
#include "tests/ran/rlc/test_pool.h"
#include "tests/ran/rlc_um/checked_um.h"

namespace gstack::ran {

using Bytes = std::vector<uint8_t>;

// ran-protocols.md 6.8.2: 5QI 1 with 6 bits, 5QI 2 with 12
inline RlcConfig um_config(uint8_t sn_bits) {
  return {.mode = RlcConfig::Mode::Um,
          .sn_bits = sn_bits,
          .t_poll_retransmit_ms = 0,
          .poll_pdu = 0,
          .poll_byte = 0,
          .max_retx_threshold = 0,
          .t_reassembly_ms = 35,
          .t_status_prohibit_ms = 0,
          .discard_ms = static_cast<uint16_t>(sn_bits == 6 ? 75 : 100)};
}

inline constexpr BearerId kUmBearer{{UeIndex{3}, 7}, 5, 1};

// One UM entity, the fakes around it and, unless a test exhausts a pool, the model beside it.
class UmBench {
 public:
  struct Setup {
    uint32_t small_blocks = 128, large_blocks = 128;  // half of them for one UE
    bool checked = true;
  };
  explicit UmBench(const RlcConfig& config) : UmBench(config, Setup{}) {}
  UmBench(const RlcConfig& config, const Setup& setup)
      : sink(ran),
        air("air", 16384, 4),
        small("small", 2304, setup.small_blocks),
        large("large", 9344, setup.large_blocks),
        factory({.entities = 1,
                 .um_entities = 2,
                 .am_window = 64,
                 .dl_sdus = 1024,
                 .assembly_blocks = setup.small_blocks,
                 .assembly_large_blocks = setup.large_blocks},
                *small, *large) {
    ran.stop_recording();
    if (setup.checked) {
      checked.emplace(config, sink);
      checked->attach(factory.open(kUmBearer, config, *checked));
      rlc_ = &*checked;
    } else {
      rlc_ = factory.open(kUmBearer, config, sink);
    }
  }

  IRlcEntity& rlc() { return *rlc_; }
  UmAuditor::State state() const { return checked->state(); }

  // An SDU with bytes that tell where they are.
  Bytes push(size_t size) {
    Bytes sdu(size);
    for (size_t i = 0; i < size; ++i) {
      sdu[i] = static_cast<uint8_t>(size_t{next_pdcp_sn} * 31 + i + i / 256);
    }
    const RlcSdu message{.bearer = bearer,
                         .sdu = ran.buffer(sdu).release(),
                         .pdcp_sn = next_pdcp_sn++,
                         .arrival_us = now_us};
    const rt::RtScope scope;
    rlc_->push_sdu(message);
    return sdu;
  }
  Bytes pull(size_t room = 10'000) {
    Bytes out(room);
    size_t size = 0;
    {
      const rt::RtScope scope;
      size = rlc_->pull_pdu(out, slot);
    }
    out.resize(size);
    return out;
  }
  // In the middle of a transport block.
  void receive(const Bytes& pdu) {
    const BufferPtr block = air->try_acquire();
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin() + 4);
    const BufferView view(block, 4, static_cast<uint32_t>(pdu.size()));
    const rt::RtScope scope;
    rlc_->on_pdu(view, slot);
  }
  // The next slots with their ticks.
  void tick(int slots = 1) {
    for (int i = 0; i < slots; ++i) {
      slot = slot + 1;
      now_us += 500;
      const rt::RtScope scope;
      rlc_->tick(slot);
    }
  }
  uint32_t discard() {
    const rt::RtScope scope;
    return rlc_->discard_expired(now_us);
  }
  void reestablish(uint16_t epoch) {
    {
      const rt::RtScope scope;
      rlc_->reestablish(epoch);
    }
    bearer.epoch = epoch;
  }

  std::vector<uint32_t> reports(RlcStatus::Type type) const {
    std::vector<uint32_t> values;
    for (const RlcStatus& status : sink.statuses) {
      if (status.type == type) {
        values.push_back(status.value);
      }
    }
    return values;
  }
  std::vector<Bytes> delivered() const {
    std::vector<Bytes> sdus;
    for (const auto& sdu : sink.sdus) {
      sdus.push_back(sdu.bytes);
    }
    return sdus;
  }

  fakes::FakeRan ran;
  fakes::FakeRlcSink sink;
  TestPool air, small, large;
  RlcFactory factory;
  std::optional<CheckedUm> checked;
  BearerId bearer = kUmBearer;
  uint32_t next_pdcp_sn = 100;
  SlotPoint slot = slot_point(kSlotPointPeriod - 40);  // SlotPoint and the clock wrap
  uint32_t now_us = 0U - 20'000;                       // during the test

 private:
  IRlcEntity* rlc_ = nullptr;
};

// --- PDUs, built apart from the code under test (TS 38.322 V17.4.0 6.2.2.3) ---------------------

inline Bytes with_data(Bytes header, std::span<const uint8_t> data) {
  header.insert(header.end(), data.begin(), data.end());
  return header;
}
inline Bytes umd(std::span<const uint8_t> sdu) { return with_data({0}, sdu); }

struct SegmentFields {
  uint32_t sn = 0;
  uint32_t so = 0;
  bool last = false;
};
inline Bytes umd(uint8_t sn_bits, const SegmentFields& fields, std::span<const uint8_t> data) {
  const uint32_t si = (fields.so == 0 ? 0b01U : fields.last ? 0b10U : 0b11U) << 6;
  Bytes header;
  if (sn_bits == 6) {
    header = {static_cast<uint8_t>(si | fields.sn)};
  } else {
    header = {static_cast<uint8_t>(si | fields.sn >> 8), static_cast<uint8_t>(fields.sn)};
  }
  if (fields.so != 0) {
    header.push_back(static_cast<uint8_t>(fields.so >> 8));
    header.push_back(static_cast<uint8_t>(fields.so));
  }
  return with_data(std::move(header), data);
}

inline Bytes part(const Bytes& bytes, size_t from, size_t to) {
  return {bytes.begin() + static_cast<std::ptrdiff_t>(from),
          bytes.begin() + static_cast<std::ptrdiff_t>(to)};
}

}  // namespace gstack::ran
