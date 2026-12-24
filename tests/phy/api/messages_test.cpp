#include "phy/api/messages.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

#include "common/buffer/spsc_ring.h"
#include "common/rt/guard.h"
#include "phy/api/rings.h"
#include "phy/common/limits.h"
#include "phy/processor/queues.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

// Sizes written in phy.md 6.3. The buffer check adds 8 bytes to every BufferRef (platform.md 4.1).
constexpr size_t kRefGrowth = GSTACK_BUFFER_CHECK ? 8 : 0;
static_assert(sizeof(PhyIndication) == 128);
static_assert(sizeof(DlSlotRequest) == 4824 + kMaxPdsch * kRefGrowth);
static_assert(sizeof(UlTtiRequest) == 2092);
static_assert(sizeof(UlSlotJob) == 4208);

template <class... T>
constexpr bool kRingElements = ((std::is_trivially_copyable_v<T> &&
                                 std::is_standard_layout_v<T>)&&...);
static_assert(kRingElements<PhyControlRequest, DlSlotRequest, UlTtiRequest, PhyIndication, RxChunk,
                            TxSlot, UlSlotJob, L1Control>);

// An indication is written for every PDU; it must not zero or construct anything.
static_assert(std::is_trivially_default_constructible_v<PhyIndication>);

// phy.md 6.1: 2 UL and 2 special slots of DDDSU stay unread at most, with these many elements each.
static_assert(2 * (3 * kMaxPusch + 2 * kMaxPucch + 1) + 2 * (2 * kMaxPucch + 1) < 512);
// phy.md 5.4: running jobs of 2 UL slots and as many detached ones.
static_assert(kMaxLdpcJobs == 2 * (2 * kMaxPusch));
// The largest DCI and UCI fit: 140 bits; two HARQ-ACK, SR and CSI parts within 256 bits.
static_assert(sizeof(DciPdu::payload) * 8 >= 140);
// A bitmap of the VRBs of the widest carrier.
static_assert(sizeof(FreqAlloc::vrb_bitmap) * 8 >= 106);

template <class Ring>
size_t capacity() {
  const auto ring = std::make_unique<Ring>();
  return ring->free_slots();
}

TEST(Rings, HaveTheDepthsOfTheTable) {  // phy.md 6.1
  EXPECT_EQ(capacity<PhyCtlRing>(), 4u);
  EXPECT_EQ(capacity<PhyDlRing>(), 8u);
  EXPECT_EQ(capacity<PhyUlRing>(), 8u);
  EXPECT_EQ(capacity<IndSlotRing>(), 8u);
  EXPECT_EQ(capacity<IndRxRing>(), 64u);
  EXPECT_EQ(capacity<IndUlRing>(), 512u);
  EXPECT_EQ(capacity<IndDlRing>(), 64u);
  EXPECT_EQ(capacity<IndTxRing>(), 16u);
  EXPECT_EQ(capacity<L1CtlRing>(), 4u);
  EXPECT_EQ(capacity<UlJobRing>(), 8u);
  EXPECT_EQ(capacity<GridFreeRing>(), 8u);
  EXPECT_EQ(capacity<L1AckRing>(), 4u);
  EXPECT_EQ(capacity<L1StepRing>(), 1u);
  EXPECT_EQ(capacity<RxChunkRing>(), 128u);
  EXPECT_EQ(capacity<TxSlotRing>(), 8u);
}

// L2 writes these codes and L1 reads them, so both would accept two exchanged values.
TEST(Codes, AreThoseOfTheSources) {
  // [FAPI-M] of phy.md 0: prachFormat, CSIType, CDMType, FreqDensity, CceRegMappingType,
  // precoderGranularity, refPoint, restrictedSetConfig, mcsTable, resourceAlloc.
  EXPECT_EQ((std::array{kPrachFormatA1, kPrachFormatA2, kPrachFormatA3, kPrachFormatB1,
                        kPrachFormatB4, kPrachFormatC0, kPrachFormatC2, kPrachFormatA1B1,
                        kPrachFormatA2B2, kPrachFormatA3B3}),
            (std::array<uint8_t, 10>{4, 5, 6, 7, 8, 9, 10, 11, 12, 13}));
  EXPECT_EQ((std::array{kCsiRsTracking, kCsiRsNonZeroPower, kCsiRsZeroPower}),
            (std::array<uint8_t, 3>{0, 1, 2}));
  EXPECT_EQ((std::array{kCdmNone, kCdmFd2, kCdm4Fd2Td2, kCdm8Fd2Td4}),
            (std::array<uint8_t, 4>{0, 1, 2, 3}));
  EXPECT_EQ((std::array{kDensityHalfEven, kDensityHalfOdd, kDensityOne, kDensityThree}),
            (std::array<uint8_t, 4>{0, 1, 2, 3}));
  EXPECT_EQ((std::array{kPrecoderRegBundle, kPrecoderAllContiguousRbs, kRefPointCrb0,
                        kRefPointCoreset0, kFreqAllocBitmap, kFreqAllocRange}),
            (std::array<uint8_t, 6>{0, 1, 0, 1, 0, 1}));
  EXPECT_EQ((std::array{kUnrestrictedSet, kRestrictedSetTypeA, kRestrictedSetTypeB, kMcsTable64Qam,
                        kMcsTable256Qam, kMcsTable64QamLowSe}),
            (std::array<uint8_t, 6>{0, 1, 2, 0, 1, 2}));
  // TS 38.211 V17.11.0 7.4.1.1.2, configuration types 1 and 2; TS 38.214 V17.16.0 Table 5.1.3.2-2,
  // fields 00, 01 and 10; TS 38.331 V17.18.0 6.3.2, order of pucch-GroupHopping.
  EXPECT_EQ((std::array{kDmrsType1, kDmrsType2}), (std::array<uint8_t, 2>{1, 2}));
  EXPECT_EQ((std::array{kTbScaling1, kTbScalingHalf, kTbScalingQuarter, kGroupHoppingNeither,
                        kGroupHoppingEnable, kGroupHoppingDisable}),
            (std::array<uint8_t, 6>{0, 1, 2, 0, 1, 2}));
}

// The reference vectors name their cases, so the meaning of a code can be checked on them.
TEST(Codes, MeanTheSameInTheVectors) {
  const auto pdcch = vectors::VectorFile::open("downlink/pdcch.vec");
  std::array<int, 2> coresets{};
  for (const auto& c : pdcch.cases()) {
    const bool coreset0 = c.name().starts_with("coreset0");
    ++coresets[coreset0 ? 1 : 0];
    EXPECT_EQ(c["coreset_type"].integer(), coreset0 ? kCoreset0 : kCoresetOther) << c.name();
    // Where the DMRS counts from, TS 38.211 V17.11.0 7.4.1.3.2.
    EXPECT_EQ(c["reference_crb"].integer(), coreset0 ? c["bwp_start"].integer() : 0) << c.name();
    // CORESET 0 is always interleaved, TS 38.211 V17.11.0 7.3.2.2.
    if (coreset0) {
      EXPECT_EQ(c["cce_reg_mapping"].integer(), kCceRegInterleaved) << c.name();
    }
  }
  EXPECT_TRUE(coresets[0] > 0 && coresets[1] > 0);

  const auto mapping = vectors::VectorFile::open("downlink/vrb_to_prb.vec");
  for (const auto& c : mapping.cases()) {
    const uint8_t context = c.name().starts_with("dedicated/") ? kVrbDedicated
                            : c.name().starts_with("css/")     ? kVrbCss
                                                               : kVrbType0Css;
    EXPECT_EQ(c["vrb_context"].integer(), context) << c.name();
  }
}

// phy.md 6.3: the PRACH counts in CRBs, so a BWP that does not start at the carrier is no special
// case. first_subcarrier counts from the carrier center.
TEST(Prach, IsPlacedByCommonResourceBlocks) {
  const auto file = vectors::VectorFile::open("uplink/prach.vec");
  int away_from_carrier_start = 0;
  for (const auto& c : file.cases()) {
    if (c.name().starts_with("occasions/")) {
      continue;
    }
    const int64_t bwp_start = c["bwp_start"].integer();
    const int64_t carrier_start = c["offset_to_carrier"].integer();
    PrachConfig config{};
    config.freq_start_crb = static_cast<uint16_t>(bwp_start + c["freq_start_rb"].integer());
    PrachPdu pdu{};
    pdu.fd_occasion = static_cast<uint8_t>(c["fd_occasion"].integer());
    constexpr int64_t kRbs = 12, kBar = 2;  // TS 38.211 V17.11.0 Table 6.3.3.2-1, 139 and 30 kHz
    const int64_t first_rb = config.freq_start_crb + kRbs * pdu.fd_occasion - carrier_start;
    EXPECT_EQ(12 * first_rb + kBar - 6 * c["carrier_n_rb"].integer(),
              c["first_subcarrier"].integer())
        << c.name();
    away_from_carrier_start += bwp_start != carrier_start ? 1 : 0;
  }
  EXPECT_GT(away_from_carrier_start, 0);
}

// The largest elements, full to the last list entry, arrive unchanged.
TEST(Rings, CarryFullRequests) {
  UlTtiRequest request;
  request.slot = {.hsfn = 1023, .sfn = 1023, .slot = 19};
  request.pusch_due = request.slot + 5;
  for (uint32_t i = 0; i < kMaxPusch; ++i) {
    PuschPdu pdu{};
    pdu.handle = i;
    pdu.uci.alpha_scaling = 3;
    request.pusch.push_back(pdu);
  }
  for (uint32_t i = 0; i < kMaxPucch; ++i) {
    PucchPdu pdu{};
    pdu.handle = 100 + i;
    pdu.csi2_bits = static_cast<uint16_t>(i);
    request.pucch.push_back(pdu);
  }
  for (uint8_t i = 0; i < kMaxPrach; ++i) {
    request.prach.push_back(
        {.format = kPrachFormatA2, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = i});
  }
  for (uint16_t i = 0; i < kMaxHarqRelease; ++i) {
    request.harq_release.push_back({.rnti = i, .harq_mask = 0x8001});
  }

  const auto ring = std::make_unique<UlJobRing>();
  UlSlotJob job{};
  job.type = UlSlotJob::Type::Slot;
  job.grid = 3;
  job.has_next = true;
  job.request = request;
  job.next = request;
  UlSlotJob received{};
  {
    const rt::RtScope real_time;
    ASSERT_TRUE(ring->try_push(job));
    ASSERT_TRUE(ring->try_pop(received));
  }

  EXPECT_EQ(received.type, UlSlotJob::Type::Slot);
  EXPECT_EQ(received.grid, 3);
  for (const UlTtiRequest* copy : {&received.request, &received.next}) {
    EXPECT_EQ(copy->slot, request.slot);
    EXPECT_EQ(copy->pusch_due, (SlotPoint{.hsfn = 0, .sfn = 0, .slot = 4}));
    ASSERT_TRUE(copy->pusch.full() && copy->pucch.full() && copy->prach.full() &&
                copy->harq_release.full());
    EXPECT_EQ(copy->pusch[kMaxPusch - 1].handle, kMaxPusch - 1);
    EXPECT_EQ(copy->pusch[kMaxPusch - 1].uci.alpha_scaling, 3);
    EXPECT_EQ(copy->pucch[kMaxPucch - 1].handle, 100 + kMaxPucch - 1);
    EXPECT_EQ(copy->pucch[kMaxPucch - 1].csi2_bits, kMaxPucch - 1);
    EXPECT_EQ(copy->prach[kMaxPrach - 1].fd_occasion, kMaxPrach - 1);
    EXPECT_EQ(copy->harq_release[kMaxHarqRelease - 1].rnti, kMaxHarqRelease - 1);
  }
}

}  // namespace
}  // namespace gstack::phy
