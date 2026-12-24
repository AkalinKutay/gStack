#pragma once

#include <array>
#include <cstdint>

#include "ran/api/types.h"
#include "ran/rrc/codec/fields.h"

// The ENUMERATED and ... PeriodicityAndOffset types of TS 38.331 V17.18.0 6.3.2 in the units of
// ran/api, for enumerated() and set_period(). Spare values are left out.
namespace gstack::ran::rrc {

template <uint32_t From, uint32_t Step, uint32_t To>
inline constexpr auto kSteps = [] {
  std::array<uint32_t, (To - From) / Step + 1> values{};
  for (uint32_t i = 0; i < values.size(); ++i) values[i] = From + Step * i;
  return values;
}();
template <size_t A, size_t B>
constexpr std::array<uint32_t, A + B> join(const std::array<uint32_t, A>& a,
                                           const std::array<uint32_t, B>& b) {
  std::array<uint32_t, A + B> all{};
  for (size_t i = 0; i < A; ++i) all[i] = a[i];
  for (size_t i = 0; i < B; ++i) all[A + i] = b[i];
  return all;
}

// SearchSpace.nrofCandidates
inline constexpr std::array<uint32_t, 8> kCandidates{0, 1, 2, 3, 4, 5, 6, 8};
// TimeAlignmentTimer
inline constexpr std::array<uint32_t, 8> kTimeAlignmentMs{500,  750,  1280,  1920,
                                                          2560, 5120, 10240, kInf16};

// --- RLC --------------------------------------------------------------------------------------

inline constexpr std::array<uint32_t, 2> kAmSnBits{12, 18};
inline constexpr std::array<uint32_t, 2> kUmSnBits{6, 12};
inline constexpr auto kPollRetransmitMs =
    join(kSteps<5, 5, 250>,
         std::array<uint32_t, 13>{300, 350, 400, 450, 500, 800, 1000, 2000, 4000, 1, 2, 3, 4});
// p65536, the 23rd, has no place in RlcConfig.poll_pdu
inline constexpr std::array<uint32_t, 24> kPollPdu{
    4,    8,     16,    32,    64,    128,   256,   512,   1024,  2048,  4096,    6144,
    8192, 12288, 16384, 20480, 24576, 28672, 32768, 40960, 49152, 57344, kUnused, kInf16};
// kB and mB are 10^3 and 10^6 bytes ("kBytes", RLC-Config)
inline constexpr std::array<uint32_t, 44> kPollByte{
    1'000,      2'000,      5'000,      8'000,      10'000,     15'000,     25'000,     50'000,
    75'000,     100'000,    125'000,    250'000,    375'000,    500'000,    750'000,    1'000'000,
    1'250'000,  1'500'000,  2'000'000,  3'000'000,  4'000'000,  4'500'000,  5'000'000,  5'500'000,
    6'000'000,  6'500'000,  7'000'000,  7'500'000,  8'000'000,  9'000'000,  10'000'000, 11'000'000,
    12'000'000, 13'000'000, 14'000'000, 15'000'000, 16'000'000, 17'000'000, 18'000'000, 20'000'000,
    25'000'000, 30'000'000, 40'000'000, kInf32};
inline constexpr std::array<uint32_t, 8> kMaxRetx{1, 2, 3, 4, 6, 8, 16, 32};
inline constexpr auto kReassemblyMs = join(kSteps<0, 5, 100>, kSteps<110, 10, 200>);
inline constexpr auto kStatusProhibitMs =
    join(kSteps<0, 5, 250>,
         std::array<uint32_t, 11>{300, 350, 400, 450, 500, 800, 1000, 1200, 1600, 2000, 2400});

// --- MAC --------------------------------------------------------------------------------------

inline constexpr std::array<uint32_t, 16> kPrioritisedBitRate{
    // kByte/s
    0, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536, kInf32};
inline constexpr std::array<uint32_t, 9> kBucketMs{5, 10, 20, 50, 100, 150, 300, 500, 1000};
inline constexpr std::array<uint32_t, 16> kBsrPeriodicMs{
    1, 5, 10, 16, 20, 32, 40, 64, 80, 128, 160, 320, 640, 1280, 2560, kInf16};
inline constexpr std::array<uint32_t, 11> kBsrRetxMs{10,  20,   40,   80,   160,  320,
                                                     640, 1280, 2560, 5120, 10240};
inline constexpr std::array<uint32_t, 8> kPhrPeriodicMs{10, 20, 50, 100, 200, 500, 1000, kInf16};
inline constexpr std::array<uint32_t, 8> kPhrProhibitMs{0, 10, 20, 50, 100, 200, 500, 1000};
inline constexpr std::array<uint32_t, 4> kPhrChangeDb{1, 3, 6, kUnused};
inline constexpr std::array<uint32_t, 8> kSrProhibitMs{1, 2, 4, 8, 16, 32, 64, 128};
inline constexpr std::array<uint32_t, 5> kSrTransMax{4, 8, 16, 32, 64};
inline constexpr std::array<uint32_t, 24> kDrxOnMs{1,   2,   3,   4,   5,   6,    8,    10,
                                                   20,  30,  40,  50,  60,  80,   100,  200,
                                                   300, 400, 500, 600, 800, 1000, 1200, 1600};
inline constexpr std::array<uint32_t, 23> kDrxInactivityMs{
    0, 1, 2, 3, 4, 5, 6, 8, 10, 20, 30, 40, 50, 60, 80, 100, 200, 300, 500, 750, 1280, 1920, 2560};
inline constexpr std::array<uint32_t, 17> kDrxRetransmissionSlots{
    0, 1, 2, 4, 6, 8, 16, 24, 33, 40, 64, 80, 96, 112, 128, 160, 320};
inline constexpr std::array<uint32_t, 20> kDrxLongCycleMs{10,   20,   32,   40,   60,   64,   70,
                                                          80,   128,  160,  256,  320,  512,  640,
                                                          1024, 1280, 2048, 2560, 5120, 10240};

// --- PHY --------------------------------------------------------------------------------------

inline constexpr std::array<uint32_t, 13> kCsiRsPeriod{4,  5,  8,  10,  16,  20, 32,
                                                       40, 64, 80, 160, 320, 640};
inline constexpr std::array<uint32_t, 10> kCsiReportPeriod{4, 5, 8, 10, 16, 20, 40, 80, 160, 320};
// SchedulingRequestResourceConfig; those of the subslots have no place in SrConfig
inline constexpr std::array<uint32_t, 15> kSrPeriod{kUnused, kUnused, 1,  2,  4,   5,   8,  10,
                                                    16,      20,      40, 80, 160, 320, 640};
inline constexpr std::array<uint32_t, 17> kSrsPeriod{1,  2,  4,  5,   8,   10,  16,   20,  32,
                                                     40, 64, 80, 160, 320, 640, 1280, 2560};
inline constexpr std::array<uint32_t, 7> kPucchCodeRateX100{8, 15, 25, 35, 45, 60, 80};
inline constexpr std::array<uint32_t, 8> kAlphaX10{0, 4, 5, 6, 7, 8, 9, 10};
// nrofHARQ-ProcessesForPDSCH; 8 is its absence
inline constexpr std::array<uint32_t, 6> kDlHarqProcesses{2, 4, 6, 10, 12, 16};
inline constexpr std::array<uint32_t, 8> kT304Ms{50, 100, 150, 200, 500, 1000, 2000, 10000};

// --- PDCP -------------------------------------------------------------------------------------

inline constexpr std::array<uint32_t, 16> kDiscardMs{10,  20,  30,  40,  50,  60,  75,   100,
                                                     150, 200, 250, 300, 500, 750, 1500, kInf16};
// "infinity" is the absence of the field
inline constexpr std::array<uint32_t, 36> kReorderingMs{
    0,   1,   2,   4,    5,    8,    10,   15,   20,   30,   40,   50,
    60,  80,  100, 120,  140,  160,  180,  200,  220,  240,  260,  280,
    300, 500, 750, 1000, 1250, 1500, 1750, 2000, 2250, 2500, 2750, 3000};

}  // namespace gstack::ran::rrc
