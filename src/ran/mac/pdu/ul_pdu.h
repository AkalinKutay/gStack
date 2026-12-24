#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"
#include "ran/mac/pdu/lcid.h"

// MAC PDU on the UL-SCH, TS 38.321 V17.15.0 6.1.2 and 6.1.3. The PDU comes from the air and may
// hold anything: nothing here reads beyond the span or keeps a reference to it.
//
//   const UlControl control = read_ul_control(pdu);   // whose PDU it is, before any SDU leaves
//   UlPduReader reader(pdu);
//   for (UlSubPdu sub{}; reader.next(sub);) {
//     // if sub.lcid is a channel of the UE: BufferView(tb, sub.offset, sub.len) goes to its RLC
//   }
namespace gstack::ran {

// Why the reading ended (5.13, ran-protocols.md 2.7). In all cases but Complete the rest of the PDU
// is lost; what came before is valid.
enum class UlPduEnd : uint8_t {
  Complete,         // padding or the end of the PDU
  ReservedLcid,     // no meaning in this release
  UnsupportedLcid,  // the gNB never configures it
  BadLength,        // a subheader, or the length in it, reaches beyond the PDU
  TooManySubPdus    // more than max_sub_pdus()
};

// The largest TB holds 7040 empty SDUs, which MAC and RLC could not take within the slot. Traffic
// does not reach the limit: a subPDU with a UDP or TCP packet has more than 32 octets, and the
// first 32 leave room for the STATUS PDUs and the CEs (ran-protocols.md 2.7).
constexpr size_t max_sub_pdus(size_t pdu_bytes) noexcept { return 32 + pdu_bytes / 32; }

struct UlSubPdu {
  Lcid lcid;
  uint32_t offset, len;  // the SDU or CE, without subheader, from the start of the PDU
};

class UlPduReader {
 public:
  GSTACK_RT explicit UlPduReader(std::span<const uint8_t> pdu) noexcept : pdu_(pdu) {}

  // The next SDU or CE, in the order of the PDU, max_sub_pdus() times at most: read_ul_control()
  // and the loop over the SDUs stop at the same one. An LCID of 1 to 32 may be a channel that the
  // UE does not have; the caller then skips this subPDU only. The size of a fixed-size CE and of a
  // CCCH SDU is the right one; an SDU of a channel may be empty.
  [[nodiscard]] GSTACK_RT bool next(UlSubPdu& out) noexcept;
  // Valid once next() has returned false.
  GSTACK_RT UlPduEnd end() const noexcept { return end_; }

 private:
  bool stop(UlPduEnd end) noexcept;

  std::span<const uint8_t> pdu_;
  size_t at_ = 0;
  size_t n_read_ = 0;
  UlPduEnd end_ = UlPduEnd::Complete;
};

struct BsrReport {  // 6.1.3.1
  enum class Format : uint8_t { Short, ShortTruncated, Long, LongTruncated } format;
  uint8_t lcg_mask;                    // set mask; short formats: the LCG of the only size
  uint8_t n_sizes;                     // LongTruncated: may be less than the LCGs in the mask
  std::array<uint8_t, kMaxLcg> sizes;  // Buffer Size fields in the order of the report
};

struct PowerHeadroom {  // 6.1.3.8, FR1; TS 38.133 V17.23.0 10.1.17.1.1 and 10.1.18.1
  int8_t ph_db;         // lower limit of the reported range; -33: below -32 dB
  int8_t p_cmax_dbm;    // the same for P_CMAX,f,c; -30: below -29 dBm
  bool power_backoff;   // P field
};

// The CEs and the CCCH SDU of a PDU. If one comes twice, the last one counts.
struct UlControl {
  std::optional<Rnti> c_rnti;
  std::optional<BsrReport> bsr;
  std::optional<PowerHeadroom> phr;
  std::optional<UlSubPdu> ccch;  // 6 octets, or 8 with kUlLcidCcch1 and kUlLcidRedCapCcch1
  uint16_t n_bad_ces = 0;        // ignored BSRs: wrong size or the reserved index
  UlPduEnd end = UlPduEnd::Complete;
};
GSTACK_RT UlControl read_ul_control(std::span<const uint8_t> pdu) noexcept;

struct BufferStatus {
  // Upper limits, without RLC and MAC headers; kInf32: more than the largest level.
  std::array<uint32_t, kMaxLcg> bytes;
  uint8_t known;  // set mask: LCGs whose bytes the report tells; the others keep their old value
};
// lcg_priority: the highest priority, which is the lowest value, of the logical channels in each
// LCG. A long truncated BSR leaves out the sizes of the LCGs with the lowest priority (5.4.5).
GSTACK_RT BufferStatus buffer_status(const BsrReport& report,
                                     std::span<const uint8_t, kMaxLcg> lcg_priority) noexcept;

}  // namespace gstack::ran
