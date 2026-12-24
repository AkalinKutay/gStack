#pragma once

// The LLRs of the whole receiver, for modules that do not see each other (phy.md 7): int8_t in
// [-127, 127], positive for a 0 bit.
namespace gstack::phy {

// Steps per unit of ln(P(b = 0) / P(b = 1)): steps of 1/4, clipped at 31.75. Fixed, so that
// transmissions can be combined whatever their modulation is; decoder offsets count in these steps.
inline constexpr float kLlrScale = 4.0F;

}  // namespace gstack::phy
