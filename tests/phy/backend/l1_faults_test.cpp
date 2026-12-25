// The common tests of the L1 back ends, themselves tested: every fault that ReferenceL1 can have
// makes the test fail that is there for it (docs/phy.md 8.2).

#include <gtest/gtest.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tests/phy/backend/checks.h"
#include "tests/phy/backend/failures.h"
#include "tests/phy/backend/reference_l1.h"

namespace gstack::phy::backend {
namespace {

L1Check check_named(std::string_view name) {
  for (const L1Check& check : l1_checks()) {
    if (check.name == name) {
      return check;
    }
  }
  throw std::invalid_argument("no check " + std::string(name));
}

struct FaultCase {
  const char* name;
  Fault fault;
  const char* check;
};

#define GSTACK_FAULT(fault, check) \
  FaultCase { #fault, Fault::fault, #check }

const std::vector<FaultCase> kFaults = {
    GSTACK_FAULT(DlNoPhaseCompensation, Cell20MHz),
    GSTACK_FAULT(DlLevel, Cell40MHz),
    GSTACK_FAULT(DlLevel, SsbInsidePdsch),
    GSTACK_FAULT(DlLevelOfAnotherCell, Cell40MHz),
    GSTACK_FAULT(DlLongCoresetMissing, PdcchVectors),
    GSTACK_FAULT(DlOneSampleLate, PdcchVectors),
    GSTACK_FAULT(DlOneSampleLate, PdschVectors),
    GSTACK_FAULT(DlUlSymbolsNotSilent, Cell20MHz),
    GSTACK_FAULT(DlMaskOfWholeSlot, Cell20MHz),
    GSTACK_FAULT(DlNoUlGrants, Cell20MHz),
    GSTACK_FAULT(DlEighthPdschMissing, Cell20MHz),
    GSTACK_FAULT(DlRetransmissionAsRv0, Cell40MHz),
    GSTACK_FAULT(DlPeriodicCsiRsOnlyLate, Cell20MHz),
    GSTACK_FAULT(DlAperiodicCsiRsMissing, CsiRsVectors),
    GSTACK_FAULT(DlFrozenSfn, Cell40MHz),
    GSTACK_FAULT(DlNoLateRequest, LateMessages),
    GSTACK_FAULT(DlLateMessageUsedLater, LateMessages),
    GSTACK_FAULT(DlLateMessageReported, LateMessages),
    GSTACK_FAULT(DlLateMessageLeaks, LateMessages),
    GSTACK_FAULT(DlForeignSlotNotReported, MessagesForOtherSlots),
    GSTACK_FAULT(DlRefusedMessageLeaks, MessagesForOtherSlots),
    GSTACK_FAULT(DlSkippedSlotSpoilsMessage, SeveralSlotsInOneStep),
    GSTACK_FAULT(DlMessagesWaitForStart, MessagesOutsideRunning),
    GSTACK_FAULT(DlSignalBehindTheDl, MalformedMessages),
    GSTACK_FAULT(DlMalformedMessageCountsAsLate, MalformedMessages),
    GSTACK_FAULT(DlSilentWithoutMessage, MibWithoutMessages),
    GSTACK_FAULT(DlSlotSkippedWithoutMessage, LateMessages),
    GSTACK_FAULT(DlTimeOfNextSlot, LastHyperframe),
    GSTACK_FAULT(DlBchMissingNotReported, MibOfL2),
    GSTACK_FAULT(DlSilentWithoutSsbPdu, MibOfL2),
    GSTACK_FAULT(DlInvalidMibUsed, MibOfL2),
    GSTACK_FAULT(DlNewMibForgotten, MibWithoutMessages),
    GSTACK_FAULT(DlBlockIndexIgnored, MibOfL2),
    GSTACK_FAULT(DlInvalidPduStopsSlot, InvalidPdus),
    GSTACK_FAULT(DlInvalidPduSent, InvalidPdus),
    GSTACK_FAULT(DlDciErrorCountsAllLists, InvalidPdus),
    GSTACK_FAULT(DlForeignTxDataUsed, PartsOfAnotherSlot),
    GSTACK_FAULT(DlTxErrBehindInvalidSfn, PartsOfAnotherSlot),
    GSTACK_FAULT(DlLengthOfTbIgnored, TbsAndPdschsApart),
    GSTACK_FAULT(DlSamplesSpoiledByUl, BothDirections),
    GSTACK_FAULT(DlTbKept, SeveralSlotsInOneStep),
    GSTACK_FAULT(DlTbKept, TbsAndPdschsApart),
    GSTACK_FAULT(AcceptsConfigBeyondLimits, ConfigBeyondLimits),
    GSTACK_FAULT(ForgetsCellOnBadConfig, ConfigBeyondLimits),
    GSTACK_FAULT(NamesNoConfigField, ContradictoryConfig),
    GSTACK_FAULT(ErrorBehindResponse, ContradictoryConfig),
    GSTACK_FAULT(StartsWithoutConfig, ControlStates),
    GSTACK_FAULT(ReconfiguresWhileRunning, ControlStates),
    GSTACK_FAULT(StaysRunningAfterStop, ControlStates),
    GSTACK_FAULT(DlBudgetOfAnotherBackend, ControlStates),
    GSTACK_FAULT(WorksOnNotify, NothingBeforeStep),
    GSTACK_FAULT(ErrorsFillTheRing, MoreErrorsThanPlaces),
    GSTACK_FAULT(ResponseBeforeResults, StopWithOpenRequests),
    GSTACK_FAULT(UlTbBitWrong, PuschVectors),
    GSTACK_FAULT(UlUciBitsReversed, PuschUciVectors),
    GSTACK_FAULT(UlSrMissing, PucchVectors),
    GSTACK_FAULT(UlSecondHopIgnored, PuschVectors),
    GSTACK_FAULT(UlSecondHopIgnored, PucchFormat1Limits),
    GSTACK_FAULT(UlPoorReceiver, PuschA4_12),
    GSTACK_FAULT(UlNoDtx, PuschDtx),
    GSTACK_FAULT(UlNoDtx, PucchFormat0Limits),
    GSTACK_FAULT(UlNoDtx, PucchDtx),
    GSTACK_FAULT(UlPrachDeaf, PrachVectors),
    GSTACK_FAULT(UlPrachFalseAlarms, PrachLimits),
    GSTACK_FAULT(UlRachWrongOccasion, PrachVectors),
    GSTACK_FAULT(UlTimingSign, PuschVectors),
    GSTACK_FAULT(UlTimingSign, TimingAdjustment),
    GSTACK_FAULT(UlTimingAdvanceBias, PrachVectors),
    GSTACK_FAULT(UlWrongMeasurements, PuschMeasurements),
    GSTACK_FAULT(UlWrongMeasurements, PucchMeasurements),
    GSTACK_FAULT(UlWrongMeasurements, PrachMeasurements),
    GSTACK_FAULT(UlNoIterations, PuschMeasurements),
    GSTACK_FAULT(UlNoMargin, PuschMeasurements),
    GSTACK_FAULT(UlNackAsAck, PucchFormat1Limits),
    GSTACK_FAULT(UlLosesPreambles, PrachLimits),
    GSTACK_FAULT(UlLosesFormat0, PucchFormat0Limits),
    GSTACK_FAULT(UlTwoAcksMissing, PuschUciVectors),
    GSTACK_FAULT(UlShortCsiMissing, PuschUciVectors),
    GSTACK_FAULT(UlNothingInSpecialSlot, PucchVectors),
    GSTACK_FAULT(UlPhaseSign, PuschVectors),
    GSTACK_FAULT(UlPhaseSign, PucchVectors),
    GSTACK_FAULT(UlSecondAntennaIgnored, PuschA5_12),
    GSTACK_FAULT(UlSecondAntennaIgnored, PucchFormat2Limits),
    GSTACK_FAULT(UlNoCrcForDtx, HarqRecords),
    GSTACK_FAULT(UlCrcTwice, ChannelsSideBySide),
    GSTACK_FAULT(UlDataBeforeCrc, ChannelsSideBySide),
    GSTACK_FAULT(UlNoUciForPusch, PuschUciVectors),
    GSTACK_FAULT(UlResultsOneStepLate, ChannelsSideBySide),
    GSTACK_FAULT(UlResultsOneStepLate, FourUlSlotsInOneStep),
    GSTACK_FAULT(UlErrorsInOneRing, LateRequests),
    GSTACK_FAULT(UlErrorsInOneRing, EarlyDue),
    GSTACK_FAULT(UlSecondSlotReadsFirstGrid, FourUlSlotsInOneStep),
    GSTACK_FAULT(UlNoLateRequest, LateRequests),
    GSTACK_FAULT(UlLooksForRequestTooLate, LateRequests),
    GSTACK_FAULT(UlLateRequestIgnored, LateRequests),
    GSTACK_FAULT(UlLateNewDataKeepsRecord, LateRequestsAndRecords),
    GSTACK_FAULT(UlLateReleaseIgnored, LateRequestsAndRecords),
    GSTACK_FAULT(UlLostSamplesIgnored, LostSamples),
    GSTACK_FAULT(UlEarlyDueAccepted, EarlyDue),
    GSTACK_FAULT(UlInvalidPduNotClosed, InvalidUlPdus),
    GSTACK_FAULT(UlInvalidPduErrorAfterCrc, InvalidUlPdus),
    GSTACK_FAULT(UlRetransmissionOfOtherSize, RetransmissionOfAnotherTb),
    GSTACK_FAULT(UlMismatchDropsRecord, RetransmissionOfAnotherTb),
    GSTACK_FAULT(UlReleaseIgnored, HarqRecords),
    GSTACK_FAULT(UlReleaseTooMuch, HarqRecords),
    GSTACK_FAULT(UlDtxIsCombined, SoftBitsAreProtected),
    GSTACK_FAULT(UlLostSlotIsCombined, SoftBitsAreProtected),
    GSTACK_FAULT(UlRowsOfLastTransmission, RowsOfAllTransmissions),
    GSTACK_FAULT(UlRowsForgottenWithoutDecoding, RowsOfAllTransmissions),
    GSTACK_FAULT(UlReleaseBehindPdus, HarqRecords),
    GSTACK_FAULT(UlRecordsWithoutRnti, TwoUesOneProcessNumber),
    GSTACK_FAULT(UlProcessTwiceInASlot, ProcessTwiceInASlot),
    GSTACK_FAULT(UlNewDataKeepsLlrs, HarqRecords),
    GSTACK_FAULT(UlDtxDropsRecord, HarqRecords),
    GSTACK_FAULT(UlDtxOfNewDataKeepsRecord, HarqRecords),
    GSTACK_FAULT(UlDecodesAgain, DecodedCodeBlocksStay),
    GSTACK_FAULT(UlDeadlineIgnored, DecodingDeadline),
    GSTACK_FAULT(UlDeadlineNotReported, DecodingDeadline),
    GSTACK_FAULT(UlDeadlineDropsLlrs, DecodingDeadline),
    GSTACK_FAULT(UlDeadlineDropsUci, UciBehindTheDeadline),
    GSTACK_FAULT(UlTbCrcIgnored, WrongCrcOfTheTb),
    GSTACK_FAULT(UlNoWrap, LastHyperframeUplink),
    GSTACK_FAULT(UlExhaustionNotReported, EmptyPool),
    GSTACK_FAULT(UlExhaustionDropsLlrs, EmptyPool),
    GSTACK_FAULT(UlReusesBlockOfL2, PuschVectors),
    GSTACK_FAULT(UlStopLeavesRequests, StopWithOpenRequests),
    GSTACK_FAULT(UlStopKeepsRecords, RecordsEndWithTheCell),
    GSTACK_FAULT(UlDependsOnRuns, SameInputSameOutput),
};

const auto fault_name = [](const auto& info) {
  return std::string(info.param.name) + "_" + info.param.check;
};

class FaultyL1Test : public testing::TestWithParam<FaultCase> {};
INSTANTIATE_TEST_SUITE_P(Phy, FaultyL1Test, testing::ValuesIn(kFaults), fault_name);

TEST_P(FaultyL1Test, IsNoticed) {
  const L1Check check = check_named(GetParam().check);
  EXPECT_GT(count_failures([&] { check.run(reference_factory(GetParam().fault)); }), 0);
}

// A fault that no test looks for would be a rule without a test.
TEST(FaultyL1, EveryFaultIsTried) {
  for (int value = 1; value <= static_cast<int>(kLastFault); ++value) {
    EXPECT_TRUE(std::ranges::any_of(
        kFaults, [&](const FaultCase& c) { return static_cast<int>(c.fault) == value; }))
        << "fault number " << value;
  }
}

}  // namespace
}  // namespace gstack::phy::backend
