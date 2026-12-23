#pragma once

#include "core/nas/wire.h"

namespace gstack::core::nas {

// TS 24.007 V17.5.0 11.2.1.1; half octets apart. half_v comes in pairs, the first in bits 1 to 4.
enum class Format : uint8_t { half_v, v, lv, lv_e, half_tv, tv, tlv, tlv_e };
enum class Presence : uint8_t { mandatory, conditional, optional };

// One row of a table in TS 24.501 V17.18.1 clause 8.2 or 8.3. The header elements are not rows.
struct IeRow {
  static constexpr uint32_t kNoLimit = 0xFFFFFFFF;  // "n" in the table

  uint8_t iei;  // half_tv: in bits 5 to 8; 0: imperative part
  const char* name;
  Presence presence;
  Format format;
  uint32_t min, max;  // of the whole element, as in the table; half_v: 1

  // Null in rows without a member of the message: the element is skipped.
  bool (*present)(const void* message) noexcept;
  bool (*decode)(void* message, Octets value, Direction) noexcept;
  bool (*encode)(const void* message, Writer&, Direction) noexcept;
};

struct MessageInfo {
  const char* name;
  bool uplink, downlink;
  std::span<const IeRow> ies;
  // Static conditions of the conditional elements; null: none
  bool (*conditions_met)(const void* message) noexcept;
};

}  // namespace gstack::core::nas
