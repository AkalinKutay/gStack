#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "common/buffer/pool.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/sched/broadcast/common_pdsch.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"
#include "ran/mac/tables/tbs.h"

// A cell for tests of random access and broadcast, and what a UE sees of its DL slots, written from
// the standards without the code under test.
namespace gstack::ran::test {

inline constexpr uint16_t kPci = 500;

// The example cells of ran-protocols.md 6.1: 20 MHz with k_SSB = 0, 40 MHz with k_SSB = 12.
std::unique_ptr<CellConfig> example_cell(int bandwidth_mhz);

// Blocks for messages and TBs. The destructor aborts if one has not come back.
class Pool {
 public:
  Pool(uint32_t block_bytes, uint32_t count);
  BufferPool& pool() noexcept { return *pool_; }
  BufferPtr copy(std::span<const uint8_t> bytes);

 private:
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

struct Scheduler {  // the parts of mac/sched that both have to do with
  explicit Scheduler(const CellConfig& config, uint32_t tb_blocks = 64);
  void advance(SlotPoint slot) noexcept;  // the slot to schedule

  Pool tb_dl;
  CellLayout layout;
  TbsTable tbs;
  Harq harq;
  DlGrid dl;
  UlGrid ul;
  PdcchAllocator pdcch;
  PucchAllocator pucch;
  CommonPdsch pdsch;
};

// Empty, for the slot
void clear(phy::DlSlotRequest& request, SlotPoint slot) noexcept;
// Gives back the rights to the TBs in it
void drop_tbs(phy::DlSlotRequest& request) noexcept;

// --- The UE -------------------------------------------------------------------------------------

inline bool is_dl_slot(SlotPoint slot) { return slot.slot % 10 <= 7; }  // 7 DL, special, 2 UL

// TBS of TS 38.214 V17.16.0 5.1.3.2 in bits, for QPSK of MCS table 1
uint32_t reference_tbs(uint32_t n_symbols, uint32_t n_dmrs_symbols, uint32_t n_prb, uint8_t mcs);

// The DCIs with this RNTI. They must be where a UE that has no configuration looks for them.
std::vector<phy::DciPdu> dcis(const phy::DlSlotRequest& request, Rnti rnti);
std::vector<phy::DciPdu> ul_dcis(const phy::DlSlotRequest& request, Rnti rnti);
DciPayload payload_of(const phy::DciPdu& dci);

// The TB that the DCI points to. Checks everything that such a UE takes for granted about the PDSCH
// against what L1 has been told.
enum class Pdsch : uint8_t { Sib1, Other };
// What a PDSCH or PUSCH for a UE without configuration has by the standards, with the MCS of its
// DCI or RAR: everything about modulation, coding, DMRS and BWP but the TB size and the RBs
template <class Pdu>
void check_basics(const CellConfig& cell, const Pdu& pdu, uint8_t mcs);
std::vector<uint8_t> receive(const CellConfig& cell, const phy::DlSlotRequest& request, Rnti rnti,
                             const PdschAlloc& alloc, Pdsch kind);

}  // namespace gstack::ran::test
