#pragma once

#include "ran/api/types.h"

// Values of the LCID field that the gNB uses, TS 38.321 V17.15.0 Tables 6.2.1-1 and 6.2.1-2.
// 1 to 32 are the logical channels of DCCH and DTCH in both directions.
namespace gstack::ran {

inline constexpr Lcid kMaxChannelLcid = 32;
inline constexpr Lcid kLcidPadding = 63;

inline constexpr Lcid kDlLcidCcch = 0;
inline constexpr Lcid kDlLcidTimingAdvance = 61;
inline constexpr Lcid kDlLcidContentionResolution = 62;

inline constexpr Lcid kUlLcidCcch1 = 0;  // 64 bits
inline constexpr Lcid kUlLcidRedCapCcch = 35;
inline constexpr Lcid kUlLcidRedCapCcch1 = 36;
inline constexpr Lcid kUlLcidCcch = 52;  // 48 bits
inline constexpr Lcid kUlLcidSinglePhr = 57;
inline constexpr Lcid kUlLcidCRnti = 58;
inline constexpr Lcid kUlLcidShortTruncatedBsr = 59;
inline constexpr Lcid kUlLcidLongTruncatedBsr = 60;
inline constexpr Lcid kUlLcidShortBsr = 61;
inline constexpr Lcid kUlLcidLongBsr = 62;

}  // namespace gstack::ran
