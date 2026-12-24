#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

#include "common/rt/guard.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"

namespace gstack::ran {
namespace {

// --- Messages between threads -----------------------------------------------------------------

template <class... T>
constexpr bool kRingElements = ((std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T> &&
                                 std::is_trivially_default_constructible_v<T>)&&...);
static_assert(kRingElements<RlcSdu, RlcRxSdu, RlcStatus, L2Command, L2Event, UpCommand, UpEvent>);

// The sizes of ran-protocols.md 14. The buffer check adds 8 bytes to every BufferRef.
constexpr size_t kRefGrowth = GSTACK_BUFFER_CHECK ? 8 : 0;
static_assert(sizeof(RlcSdu) == 32 + kRefGrowth && sizeof(RlcRxSdu) == 32 + kRefGrowth);
static_assert(sizeof(RlcStatus) == 16);
static_assert(sizeof(L2Command) == 40 + kRefGrowth && sizeof(L2Event) == 48 + kRefGrowth);
static_assert(sizeof(UpCommand) == 88 && sizeof(UpEvent) == 36);
static_assert(sizeof(UeL2Config) == 1888);
// 128 entries of 1920 bytes, each on cache lines of its own, and the free list
static_assert(alignof(UeConfigPool) == kCacheLine && sizeof(UeConfigPool) == 246'080);

template <class Ring>
size_t capacity() {
  const auto ring = std::make_unique<Ring>();
  return ring->free_slots();
}

TEST(Rings, HaveTheCapacitiesOfTheTable) {  // ran-protocols.md 10.2
  EXPECT_EQ(capacity<DlSduRing>(), 8192U);
  EXPECT_EQ(capacity<DlSrbRing>(), 512U);
  EXPECT_EQ(capacity<UlSduRing>(), 8192U);
  EXPECT_EQ(capacity<UlSrbRing>(), 512U);
  EXPECT_EQ(capacity<RlcStatusRing>(), 4096U);
  EXPECT_EQ(capacity<L2CommandRing>(), 256U);
  EXPECT_EQ(capacity<L2EventRing>(), 1024U);
  EXPECT_EQ(capacity<UpCommandRing>(), 256U);
  EXPECT_EQ(capacity<UpEventRing>(), 1024U);
}

// --- Values with a meaning outside of src/ran -------------------------------------------------

template <class E>
constexpr int code(E value) {
  return static_cast<int>(value);
}

// CauseRadioNetwork: the place in the list of TS 38.413 V17.15.0 9.4.5, counted from 0
using Cause = RadioNetworkCause;
static_assert(code(Cause::Unspecified) == 0);
static_assert(code(Cause::ReleaseDueToNgranReason) == 3);  // release-due-to-ngran-generated-reason
static_assert(code(Cause::UserInactivity) == 20);
static_assert(code(Cause::RadioConnectionWithUeLost) == 21);
static_assert(code(Cause::RadioResourcesNotAvailable) == 22);
static_assert(code(Cause::InvalidQosCombination) == 23);
static_assert(code(Cause::FailureInRadioInterfaceProcedure) == 24);
static_assert(code(Cause::UnknownPduSessionId) == 26);
static_assert(code(Cause::UnknownQosFlowId) == 27);
static_assert(code(Cause::MultiplePduSessionIdInstances) == 28);
static_assert(code(Cause::MultipleQosFlowIdInstances) == 29);
static_assert(code(Cause::AlgorithmsNotSupported) == 30);
static_assert(code(Cause::NotSupported5qi) == 34);
static_assert(code(Cause::UpIntegrityNotPossible) == 37);
static_assert(code(Cause::UpConfidentialityNotPossible) == 38);
static_assert(code(Cause::SliceNotSupported) == 39);
static_assert(code(Cause::ReleaseDueToPreemption) == 46);
// Cause, the alternatives of the CHOICE
static_assert(code(NgapCause::Group::RadioNetwork) == 0 && code(NgapCause::Group::Transport) == 1);
static_assert(code(NgapCause::Group::Nas) == 2 && code(NgapCause::Group::Protocol) == 3);
static_assert(code(NgapCause::Group::Misc) == 4);
// EstablishmentCause of TS 38.331 V17.18.0 6.2.2, RRCEstablishmentCause of TS 38.413 9.4.5
static_assert(code(EstablishmentCause::Emergency) == 0);
static_assert(code(EstablishmentCause::HighPriorityAccess) == 1);
static_assert(code(EstablishmentCause::MtAccess) == 2);
static_assert(code(EstablishmentCause::MoSignalling) == 3);
static_assert(code(EstablishmentCause::MoData) == 4);
static_assert(code(EstablishmentCause::MoVoiceCall) == 5);
static_assert(code(EstablishmentCause::MoVideoCall) == 6);
static_assert(code(EstablishmentCause::MoSms) == 7);
static_assert(code(EstablishmentCause::MpsPriorityAccess) == 8);
static_assert(code(EstablishmentCause::McsPriorityAccess) == 9);
// PDUSessionType of TS 38.413 9.4.5
static_assert(code(PduSessionType::Ipv4) == 0 && code(PduSessionType::Ipv6) == 1);
static_assert(code(PduSessionType::Ipv4v6) == 2);
// Algorithm identifiers of TS 33.501 V17.16.0 5.11.1
static_assert(code(NeaId::Nea0) == 0 && code(NeaId::Nea3) == 3);
static_assert(code(NiaId::Nia0) == 0 && code(NiaId::Nia3) == 3);
// The same coding on both sides of MAC
static_assert(code(McsTable::Qam64) == phy::kMcsTable64Qam);
static_assert(code(McsTable::Qam256) == phy::kMcsTable256Qam);
static_assert(kMaxHarq == 16 && kMaxUe * kMaxHarq == phy::kMaxHarqRelease * 16);

// C-RNTIs: TS 38.321 V17.15.0 table 7.1-1 ends at FFF2; the largest RA-RNTI (5.1.3) lies below.
static_assert(1 + 13 + 14 * 79 + 14 * 80 * 7 + 14 * 80 * 8 < kFirstTcRnti);
static_assert(kFirstTcRnti < kLastTcRnti && kLastTcRnti + 1 == kFirstRefreshRnti);
static_assert(kFirstRefreshRnti < kLastRefreshRnti && kLastRefreshRnti <= 0xFFF2);
// Long enough for the FIFO: every UE could refresh its key a hundred times before a value returns.
static_assert(kLastRefreshRnti - kFirstRefreshRnti + 1 >= 100 * static_cast<int>(kMaxUe));

// 6.8.6: DRB 1-29 are LCID 4-32, the largest LCID of a DTCH (TS 38.331 maxLC-ID)
static_assert(drb_lcid(1) == 4 && drb_lcid(29) == 32);

// --- Interfaces -------------------------------------------------------------------------------

template <class... T>
constexpr bool kInterfaces = ((std::is_abstract_v<T> && std::has_virtual_destructor_v<T>)&&...);
static_assert(
    kInterfaces<IRlcSink, IRlcEntity, IRlcFactory, ISchedulerPolicy, IPhyPort, IPdcpTx, IPdcpRx,
                IDrbSink, IDrbPdcpFactory, IFeedbackSink, IHeaderCompressor, ISdap, IN3Sink,
                IN3Port, ISrbSink, ISrbPdcp, ISrbPdcpFactory, IRrc, INgap>);

TEST(UeSchedState, IsActiveWithoutDrxAndInsideTheActiveTime) {
  const auto config = std::make_unique<UeL2Config>();
  UeSchedState ue{};
  ue.config = config.get();
  // Across the wrap of the HSFN
  ue.active_from = {.hsfn = 1023, .sfn = 1023, .slot = 18};
  ue.active_until = {.hsfn = 0, .sfn = 0, .slot = 2};
  const SlotPoint before = ue.active_from + -1;
  const rt::RtScope real_time;
  config->sched.drx.enabled = false;
  EXPECT_TRUE(ue.is_active(before));
  EXPECT_TRUE(ue.is_active(ue.active_until));
  config->sched.drx.enabled = true;
  EXPECT_FALSE(ue.is_active(before));
  EXPECT_TRUE(ue.is_active(ue.active_from));
  EXPECT_TRUE(ue.is_active({.hsfn = 0, .sfn = 0, .slot = 1}));
  EXPECT_FALSE(ue.is_active(ue.active_until));
  // An empty active time
  ue.active_until = ue.active_from;
  EXPECT_FALSE(ue.is_active(ue.active_from));
}

}  // namespace
}  // namespace gstack::ran
