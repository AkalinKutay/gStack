#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/ldpc/segmentation.h"
#include "tests/phy/backend/faults.h"

namespace gstack::phy::backend {

// Soft bits and measurements of one PUSCH.
struct PuschSignal {
  Detection detection;
  float sinr_db, rsrp_dbfs, rssi_dbfs, cfo_hz, timing_offset_ns;
  std::vector<int8_t> ul_sch;  // G LLRs behind the UCI demultiplexer
};

// The signal processing of ReferenceL1: samples to soft bits, UCI and preambles, without memory
// from one slot to the next.
class ReferenceReceiver {
 public:
  ReferenceReceiver(const L1Options& options, Fault fault);
  ~ReferenceReceiver();
  ReferenceReceiver(const ReferenceReceiver&) = delete;
  ReferenceReceiver& operator=(const ReferenceReceiver&) = delete;

  static bool is_valid_cell(const ConfigRequest& cell);
  void configure(const ConfigRequest& cell);

  // slot counts within the frame; samples: antenna after antenna. Everything below is about it.
  void take_slot(uint32_t slot, std::span<const cs16> samples);

  bool is_valid(const PuschPdu& pdu) const;
  bool is_valid(const PucchPdu& pdu) const;
  bool is_valid(const PrachPdu& pdu) const;

  PuschSignal receive(const PuschPdu& pdu, UciEntry& uci);
  void receive(const PucchPdu& pdu, UciEntry& uci);
  std::vector<RachEntry> receive(const PrachPdu& pdu);

 private:
  struct State;
  std::unique_ptr<State> state_;
};

// The parts of a UciEntry without a result.
UciEntry empty_uci(const PuschPdu& pdu, DetState state);
UciEntry empty_uci(const PucchPdu& pdu, DetState state);

}  // namespace gstack::phy::backend
