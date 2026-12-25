#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"

namespace gstack::ran::test {

// Looks at the requests for L1 and nothing else: puts every signal on its resource elements, by the
// formulas of TS 38.211 and TS 38.213, and reports what falls on an RE that is in use. It shares no
// code with src/ran/mac and knows nothing of the grid there.
//
// Beyond collisions it reports what is wrong with a request as a whole: more PDUs than phy.md 6.3
// allows, two transmissions of a UE in a UL slot, a PDSCH on an RB that the SSB touches, a PDSCH
// for SI-, RA- or P-RNTI in a slot with CSI-RS, REs that a PDSCH reserves although no CSI-RS is
// there, signals in symbols of the other direction, and PUSCH in the PUCCH band or in the RBs of
// the PRACH against the tables of ran-protocols.md 2.13.
class ReAuditor {
 public:
  explicit ReAuditor(const CellConfig& cell);

  void check(const phy::DlSlotRequest& request);
  void check(const phy::UlTtiRequest& request);

  // One line for each finding, the first 50 of them, and their number
  const std::vector<std::string>& findings() const noexcept { return findings_; }
  uint64_t count() const noexcept { return count_; }

  // How many of each kind were seen, so that a test can tell that it has tested something
  struct Seen {
    uint64_t dl_slots = 0, ul_slots = 0;
    uint64_t dci = 0, pdsch = 0, pdsch_in_ssb_slot = 0, pdsch_with_csi_rs = 0,
             pdsch_interleaved = 0;
    uint64_t pusch = 0, pusch_with_uci = 0, pusch_whole_carrier = 0;
    uint64_t pucch_f0 = 0, pucch_f2 = 0, prach = 0;
    uint32_t max_pucch_in_slot = 0;
  };
  const Seen& seen() const noexcept { return seen_; }

  // For tests of single signals: the PRBs of a PDSCH, in the order of its VRBs
  std::vector<uint32_t> pdsch_prbs(const phy::PdschPdu& pdu) const;
  // the REs of a CSI-RS resource in one RB, as (symbol, subcarrier)
  static std::vector<std::pair<uint32_t, uint32_t>> csi_rs_res(const phy::CsiRsPdu& pdu);
  // the PRBs of the REGs of a DCI
  static std::vector<uint32_t> pdcch_crbs(const phy::PdcchPdu& pdu, const phy::DciPdu& dci);

 private:
  static constexpr uint32_t kSymbols = 14, kSubcarriers = 12;
  enum class Direction : uint8_t { Dl, Ul };
  enum class Signal : uint8_t { None, Ssb, CsiRs, Pdcch, Pdsch, Prach, Pusch, Pucch0, Pucch2 };

  void start(SlotPoint slot, Direction direction);
  static std::string name_of(uint32_t use);
  // index: place of the signal in the request
  void put(Signal signal, uint32_t index, uint32_t symbol, uint32_t subcarrier);
  void put_rb(Signal signal, uint32_t index, uint32_t symbol, uint32_t prb);
  void report(const std::string& text);
  bool is_used_by(Signal signal, uint32_t symbol, uint32_t subcarrier) const;
  bool is_direction(uint32_t symbol, Direction direction) const;

  void put_ssb();
  void put_csi_rs();
  void put_pdcch(const phy::PdcchPdu& pdu, uint32_t& index);
  void put_pdsch(const phy::PdschPdu& pdu, uint32_t index);
  void put_prach(const phy::PrachPdu& pdu, uint32_t index);
  void put_pusch(const phy::PuschPdu& pdu, uint32_t index);
  void put_pucch(const phy::PucchPdu& pdu, uint32_t index);

  uint32_t n_rb_, offset_to_carrier_;
  phy::ConfigRequest phy_;
  SlotPoint slot_{};
  Direction direction_ = Direction::Dl;
  bool has_ssb_ = false, has_csi_rs_ = false;

  // By symbol and subcarrier of the carrier: 256 * Signal + index; 0: free
  std::vector<uint16_t> res_;
  std::vector<uint16_t> shifts_;  // by symbol and PRB: cyclic shifts of PUCCH format 0
  std::vector<std::string> findings_;
  uint64_t count_ = 0;
  Seen seen_;
};

}  // namespace gstack::ran::test
