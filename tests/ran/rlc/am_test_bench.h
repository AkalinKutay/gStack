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
#include "common/types.h"
#include "ran/api/interfaces.h"
#include "ran/rlc/rlc_factory.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/fakes/fake_rlc.h"
#include "tests/ran/rlc/am_auditor.h"
#include "tests/ran/rlc/test_pool.h"

namespace gstack::ran {

using Bytes = std::vector<uint8_t>;

// ran-protocols.md 3.6
inline RlcConfig drb_config() {
  return {.mode = RlcConfig::Mode::Am,
          .sn_bits = 18,
          .t_poll_retransmit_ms = 45,
          .poll_pdu = 64,
          .poll_byte = 500'000,
          .max_retx_threshold = 32,
          .t_reassembly_ms = 35,
          .t_status_prohibit_ms = 10,
          .discard_ms = kInf16};
}
inline RlcConfig srb_config() {
  return {.mode = RlcConfig::Mode::Am,
          .sn_bits = 12,
          .t_poll_retransmit_ms = 45,
          .poll_pdu = kInf16,
          .poll_byte = kInf32,
          .max_retx_threshold = 8,
          .t_reassembly_ms = 35,
          .t_status_prohibit_ms = 0,
          .discard_ms = kInf16};
}

inline constexpr BearerId kBearer{{UeIndex{3}, 7}, 4, 1};

// One AM entity, the fakes around it and, unless a test exhausts a resource, the auditor on it.
class AmBench {
 public:
  struct Setup {
    uint32_t window = 8192;
    uint32_t blocks = 1024;                           // for DL SDUs
    uint32_t small_blocks = 128, large_blocks = 128;  // half of them for one UE
    bool audited = true;
  };
  explicit AmBench(const RlcConfig& config) : AmBench(config, Setup{}) {}
  AmBench(const RlcConfig& config, const Setup& setup)
      : ran(setup.blocks),
        sink(ran),
        air("air", 16384, 4),
        small("small", 2304, setup.small_blocks),
        large("large", 9344, setup.large_blocks),
        factory({.entities = 2,
                 .am_window = setup.window,
                 .dl_sdus = setup.blocks,
                 .assembly_blocks = setup.small_blocks,
                 .assembly_large_blocks = setup.large_blocks},
                *small, *large) {
    ran.stop_recording();
    if (setup.audited) {
      auditor.emplace(config, setup.window, 9344, sink);
      auditor->attach(factory.open(kBearer, config, *auditor));
      rlc_ = &*auditor;
    } else {
      rlc_ = factory.open(kBearer, config, sink);
    }
  }

  IRlcEntity& rlc() { return *rlc_; }

  // An SDU with bytes that tell where they are.
  Bytes push(size_t size) {
    Bytes sdu(size);
    for (size_t i = 0; i < size; ++i) {
      sdu[i] = static_cast<uint8_t>(size_t{next_pdcp_sn} * 31 + i + i / 256);
    }
    const RlcSdu message{.bearer = bearer,
                         .sdu = ran.buffer(sdu).release(),
                         .pdcp_sn = next_pdcp_sn++,
                         .arrival_us = now_us()};
    const rt::RtScope scope;
    rlc_->push_sdu(message);
    return sdu;
  }
  std::vector<Bytes> push_many(size_t n, size_t size) {
    std::vector<Bytes> sdus(n);
    for (Bytes& sdu : sdus) {
      sdu = push(size);
    }
    return sdus;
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
  // Everything there is, each PDU with that room.
  std::vector<Bytes> pull_all(size_t room = 10'000) {
    std::vector<Bytes> pdus;
    for (Bytes pdu = pull(room); !pdu.empty(); pdu = pull(room)) {
      pdus.push_back(std::move(pdu));
    }
    return pdus;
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
      const rt::RtScope scope;
      rlc_->tick(slot);
    }
  }
  uint32_t now_us() const { return slot_index(slot) * 500; }

  std::vector<uint32_t> reports(RlcStatus::Type type) const {
    std::vector<uint32_t> values;
    for (const RlcStatus& status : sink.statuses) {
      if (status.type == type) {
        values.push_back(status.value);
      }
    }
    return values;
  }

  fakes::FakeRan ran;
  fakes::FakeRlcSink sink;
  TestPool air, small, large;
  RlcFactory factory;
  std::optional<AmAuditor> auditor;
  BearerId bearer = kBearer;
  uint32_t next_pdcp_sn = 100;
  SlotPoint slot = slot_point(kSlotPointPeriod - 40);  // SlotPoint wraps during the test

 private:
  IRlcEntity* rlc_ = nullptr;
};

// --- PDUs of the peer, built apart from the code under test -------------------------------------

struct PduFields {
  uint32_t sn = 0;
  bool poll = false;
  uint32_t so = 0;
  bool last = true;
};
inline Bytes amd(uint8_t sn_bits, const PduFields& fields, std::span<const uint8_t> data) {
  const uint32_t si = (fields.so != 0 ? 2U : 0U) + (fields.last ? 0U : 1U);
  Bytes pdu;
  const uint32_t first = 0x80U | (fields.poll ? 0x40U : 0U) | si << 4;
  if (sn_bits == 18) {
    pdu = {static_cast<uint8_t>(first | fields.sn >> 16), static_cast<uint8_t>(fields.sn >> 8),
           static_cast<uint8_t>(fields.sn)};
  } else {
    pdu = {static_cast<uint8_t>(first | fields.sn >> 8), static_cast<uint8_t>(fields.sn)};
  }
  if (fields.so != 0) {
    pdu.push_back(static_cast<uint8_t>(fields.so >> 8));
    pdu.push_back(static_cast<uint8_t>(fields.so));
  }
  pdu.insert(pdu.end(), data.begin(), data.end());
  return pdu;
}

struct NackFields {
  uint32_t sn = 0;
  int range = 0;  // 0: no field
  int so_start = -1, so_end = -1;
};
inline Bytes status(uint8_t sn_bits, uint32_t ack_sn, const std::vector<NackFields>& nacks = {}) {
  std::vector<bool> bits;
  const auto put = [&](uint32_t value, int n) {
    while (n-- > 0) {
      bits.push_back((value >> n & 1U) != 0);
    }
  };
  put(0, 4);
  put(ack_sn, sn_bits);
  put(nacks.empty() ? 0 : 1, 1);
  put(0, sn_bits == 18 ? 1 : 7);
  for (size_t i = 0; i < nacks.size(); ++i) {
    const NackFields& nack = nacks[i];
    put(nack.sn, sn_bits);
    put(i + 1 < nacks.size() ? 1 : 0, 1);
    put(nack.so_start >= 0 ? 1 : 0, 1);
    put(nack.range > 0 ? 1 : 0, 1);
    put(0, sn_bits == 18 ? 3 : 1);
    if (nack.so_start >= 0) {
      put(static_cast<uint32_t>(nack.so_start), 16);
      put(static_cast<uint32_t>(nack.so_end), 16);
    }
    if (nack.range > 0) {
      put(static_cast<uint32_t>(nack.range), 8);
    }
  }
  Bytes pdu(bits.size() / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    pdu[i / 8] = static_cast<uint8_t>(pdu[i / 8] | (bits[i] ? 0x80U >> (i % 8) : 0U));
  }
  return pdu;
}

inline Bytes part(const Bytes& bytes, size_t from, size_t to) {
  return {bytes.begin() + static_cast<std::ptrdiff_t>(from),
          bytes.begin() + static_cast<std::ptrdiff_t>(to)};
}

}  // namespace gstack::ran
