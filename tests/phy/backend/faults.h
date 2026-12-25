#pragma once

#include <cstdint>

namespace gstack::phy::backend {

// One rule that ReferenceL1 breaks on purpose, to show that the common tests notice it. "None": the
// back end keeps all of them.
enum class Fault : uint8_t {
  None,

  // DL waveform
  DlNoPhaseCompensation,
  DlLevel,  // 0.2 dB too strong
  DlLevelOfAnotherCell,
  DlLongCoresetMissing,  // of three symbols
  DlOneSampleLate,
  DlUlSymbolsNotSilent,  // the rest of a special slot keeps old samples
  DlMaskOfWholeSlot,     // tx_active_mask names symbols that are not DL
  DlNoUlGrants,          // UlDciRequest is not sent
  DlEighthPdschMissing,
  DlRetransmissionAsRv0,
  DlPeriodicCsiRsOnlyLate,  // missing in slots with a message
  DlAperiodicCsiRsMissing,
  DlFrozenSfn,  // the SFN of the first SSB in all of them

  // DL contract
  DlNoLateRequest,
  DlLateMessageUsedLater,      // sends the content of a late message in the next slot
  DlLateMessageReported,       // a second LateRequest when the message comes
  DlLateMessageLeaks,          // does not drop the rights in it
  DlForeignSlotNotReported,    // no SfnOutOfSync
  DlRefusedMessageLeaks,       // with SfnOutOfSync
  DlSkippedSlotSpoilsMessage,  // SfnOutOfSync for the message behind a missing one
  DlMessagesWaitForStart,      // no InvalidState
  DlSignalBehindTheDl,         // no MsgSlotErr for a signal in the gap
  DlMalformedMessageCountsAsLate,
  DlSilentWithoutMessage,  // no SSB and TRS in a slot without a message
  DlSlotSkippedWithoutMessage,
  DlTimeOfNextSlot,
  DlBchMissingNotReported,
  DlSilentWithoutSsbPdu,
  DlInvalidMibUsed,
  DlNewMibForgotten,
  DlBlockIndexIgnored,
  DlInvalidPduStopsSlot,
  DlInvalidPduSent,          // a PDSCH with a wrong TB size
  DlDciErrorCountsAllLists,  // a wrong ErrorIndication.pdu
  DlForeignTxDataUsed,       // of another slot
  DlTxErrBehindInvalidSfn,
  DlLengthOfTbIgnored,
  DlTbKept,              // a right to every TB until Stop
  DlSamplesSpoiledByUl,  // while there are samples to receive

  // Control
  AcceptsConfigBeyondLimits,
  ForgetsCellOnBadConfig,
  NamesNoConfigField,
  ErrorBehindResponse,
  StartsWithoutConfig,
  ReconfiguresWhileRunning,
  StaysRunningAfterStop,
  DlBudgetOfAnotherBackend,
  WorksOnNotify,
  ErrorsFillTheRing,  // no place for a ControlResponse
  ResponseBeforeResults,

  // UL reception
  UlTbBitWrong,
  UlUciBitsReversed,
  UlSrMissing,
  UlSecondHopIgnored,
  UlPoorReceiver,  // uses every other symbol of a PUSCH
  UlNoDtx,         // finds a signal in noise
  UlPrachDeaf,
  UlPrachFalseAlarms,
  UlRachWrongOccasion,
  UlTimingSign,
  UlTimingAdvanceBias,  // one step
  UlWrongMeasurements,
  UlNoIterations,
  UlNoMargin,
  UlNackAsAck,        // one in 300
  UlLosesPreambles,   // one in 50
  UlLosesFormat0,     // one in 64
  UlTwoAcksMissing,   // two bits on a PUSCH with 16QAM and more are DTX
  UlShortCsiMissing,  // one or two bits of CSI on a PUSCH are DTX
  UlNothingInSpecialSlot,
  UlPhaseSign,  // of the compensation for the carrier frequency
  UlSecondAntennaIgnored,

  // UL contract
  UlNoCrcForDtx,
  UlCrcTwice,
  UlDataBeforeCrc,
  UlNoUciForPusch,
  UlResultsOneStepLate,
  UlErrorsInOneRing,           // ind_ul for all of them
  UlSecondSlotReadsFirstGrid,  // of a step
  UlNoLateRequest,
  UlLooksForRequestTooLate,  // with the samples of the slot, though the one before was processed
  UlLateRequestIgnored,      // no NotProcessed for its PDUs
  UlLateNewDataKeepsRecord,
  UlLateReleaseIgnored,
  UlLostSamplesIgnored,
  UlEarlyDueAccepted,
  UlInvalidPduNotClosed,
  UlInvalidPduErrorAfterCrc,
  UlRetransmissionOfOtherSize,
  UlMismatchDropsRecord,
  UlReleaseIgnored,
  UlReleaseTooMuch,  // all processes of the RNTI
  UlDtxIsCombined,   // what lies in the resources of a missing PUSCH counts
  UlLostSlotIsCombined,
  UlRowsOfLastTransmission,
  UlRowsForgottenWithoutDecoding,  // of a transmission behind the deadline
  UlReleaseBehindPdus,
  UlRecordsWithoutRnti,
  UlProcessTwiceInASlot,  // the second PUSCH is received as well
  UlNewDataKeepsLlrs,
  UlDtxDropsRecord,
  UlDtxOfNewDataKeepsRecord,
  UlDecodesAgain,  // code blocks that were right already
  UlDeadlineIgnored,
  UlDeadlineNotReported,
  UlDeadlineDropsLlrs,
  UlDeadlineDropsUci,
  UlTbCrcIgnored,
  UlNoWrap,  // compares slots without the hyperframe
  UlExhaustionNotReported,
  UlExhaustionDropsLlrs,
  UlReusesBlockOfL2,     // the next TB goes to the block of the last RxData
  UlStopLeavesRequests,  // PDUs of requests that were waiting
  UlStopKeepsRecords,
  UlDependsOnRuns,  // results change from one instance to the next
};
inline constexpr Fault kLastFault = Fault::UlDependsOnRuns;

}  // namespace gstack::phy::backend
