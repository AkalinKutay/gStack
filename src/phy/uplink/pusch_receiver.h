#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/channel_estimator.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_uci.h"

namespace gstack::phy {

// The answers to a PUSCH that L1 did not look at (phy.md 6.4). The UciEntry is sent only if
// has_uci().
[[nodiscard]] GSTACK_RT CrcEntry crc_not_processed(const PuschPdu& pdu) noexcept;
[[nodiscard]] GSTACK_RT UciEntry uci_not_processed(const PuschPdu& pdu) noexcept;
[[nodiscard]] GSTACK_RT inline bool has_uci(const PuschPdu& pdu) noexcept {
  return pdu.uci.harq_bits != 0 || pdu.uci.csi1_bits != 0 || pdu.uci.csi2_bits != 0;
}

// What the front end leaves behind. l1-ul has one for every PUSCH of a slot, because rate
// dematching starts only when the UCI of all of them is out (phy.md 5.4).
class PuschReception {
 public:
  explicit PuschReception(size_t max_n_rb);

  // Complete but for the outcome of decoding: tb_ok = false and no code block right.
  CrcEntry crc{};
  // Complete; only with UCI.
  UciEntry uci{};
  // grant.g_bits LLRs of the UL-SCH, in the order of rate matching; empty for Dtx.
  std::span<const int8_t> ul_sch() const noexcept { return {llr_.data(), n_llr_}; }

 private:
  friend class PuschReceiver;

  AlignedVector<int8_t> llr_;
  size_t n_llr_ = 0;
};

// The front end of PUSCH, steps 1 to 10 of phy.md 3.3: channel estimate, decision whether the UE
// has sent anything, equalized and descrambled LLRs, UCI. One layer, 1 or 2 receive antennas. The
// object holds tables and working memory: one per thread, made at start-up.
class PuschReceiver {
 public:
  PuschReceiver(size_t max_antennas, size_t max_n_rb);

  // grid: all OFDM symbols of the PUSCH have arrived; it is not needed afterwards. grant: of
  // make_pusch_grant() for the same PDU.
  //
  // crc.pusch and all parts of uci are Dtx where the DM-RS are not stronger than the level that
  // noise exceeds in 1 % of all cases; margin_db is the distance to it. A part of up to 11 bits is
  // also Dtx if its LLRs do not look like a codeword.
  // sinr_db, rsrp_dbfs: per resource element and antenna; rssi_dbfs: sum over the resource blocks
  // of a symbol with DM-RS, mean over symbols and antennas. timing_offset_ns, cfo_hz: phy.md 3.6;
  // without meaning for Dtx.
  GSTACK_RT void receive(const ResourceGrid& grid, const PuschPdu& pdu, const PuschGrant& grant,
                         PuschReception& out) noexcept;

 private:
  GSTACK_RT void demodulate(const ResourceGrid& grid, const PuschPdu& pdu, const PuschGrant& grant,
                            std::span<int8_t> llr) noexcept;

  ChannelEstimator estimator_;
  ChannelEstimate estimate_;
  detail::PuschUciReceiver uci_;
  AlignedVector<cf32> symbols_;  // of one OFDM symbol
  AlignedVector<float> noise_var_;
  AlignedVector<uint8_t> sequence_;
};

}  // namespace gstack::phy
