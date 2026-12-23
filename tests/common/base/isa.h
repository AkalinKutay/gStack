#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "common/types.h"

// Reference data and scalar models for the isa_<suffix>.cpp tests. Each of those files checks that
// its compiler flags are on, runs one instruction per extension and compares with values that do
// not come from our own code.
namespace gstack::isa {

// FIPS 197 Appendix B, round 1: AES round of kAesState with kAesRoundKey gives kAesResult.
inline constexpr std::array<uint8_t, 16> kAesState = {
    0x19, 0x3d, 0xe3, 0xbe, 0xa0, 0xf4, 0xe2, 0x2b, 0x9a, 0xc6, 0x8d, 0x2a, 0xe9, 0xf8, 0x48, 0x08};
inline constexpr std::array<uint8_t, 16> kAesRoundKey = {
    0xa0, 0xfa, 0xfe, 0x17, 0x88, 0x54, 0x2c, 0xb1, 0x23, 0xa3, 0x39, 0x39, 0x2a, 0x6c, 0x76, 0x05};
inline constexpr std::array<uint8_t, 16> kAesResult = {
    0xa4, 0x9c, 0x7f, 0xf2, 0x68, 0x9f, 0x35, 0x2b, 0x6b, 0x5b, 0xea, 0x43, 0x02, 0x6a, 0x50, 0x49};

struct Product {
  uint64_t low, high;
  bool operator==(const Product&) const = default;
};
// Shift-and-xor product of two polynomials over GF(2).
Product carryless_multiply(uint64_t a, uint64_t b);

// Inputs with values that saturate, and the scalar results the helpers must reproduce.
inline constexpr std::array<int32_t, 16> kWide32 = {
    0,     1,      -1, 32767, 32768,     -32768,    -32769, 100000,
    70000, -70000, 12, -13,   INT32_MAX, INT32_MIN, 300,    -300};
inline constexpr std::array<int16_t, 32> kWide16 = {
    0,     1,     -1,     127, 128,  -128, -129, 1000, 2,  3,  4,  5,  6,  7,  8,  9,
    -1000, 32767, -32768, 100, -100, 50,   -50,  25,   11, 12, 13, 14, 15, 16, 17, 18};
std::array<int16_t, 16> saturate(const std::array<int32_t, 16>& in);
std::array<int8_t, 32> saturate(const std::array<int16_t, 32>& in);
int64_t sum(std::span<const int32_t> in);

inline constexpr std::array<cf32, 4> kA = {
    cf32{1.5F, -2.25F}, {0.0F, 3.0F}, {-7.0F, 0.125F}, {1e3F, 1e-3F}};
inline constexpr std::array<cf32, 4> kB = {
    cf32{-0.5F, 4.0F}, {2.0F, 0.0F}, {3.0F, -3.0F}, {-1e-2F, 5.0F}};
// Largest absolute component error against the product in double precision, relative to |a||b|.
double relative_error(std::span<const cf32, 4> got, bool conjugate);

}  // namespace gstack::isa
