#include <algorithm>
#include <array>
#include <cstdlib>

#include "phy/ldpc/cpu/kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

constexpr int32_t saturate(int32_t value) noexcept { return std::clamp(value, -128, 127); }

void update_row(const LdpcWorkspace& ws, const LdpcRow& row) noexcept {
  const size_t z = ws.z;
  const size_t degree = row.degree;
  const int32_t offset = row.offset;
  std::array<int32_t, 19> input{};
  for (size_t w = 0; w < z; ++w) {
    int8_t* const messages = row.messages + w * degree;
    const int32_t own = row.parity != nullptr ? row.parity[w] : 127;
    // The two smallest magnitudes; without_smallest is right for the edge that has the smallest.
    int32_t smallest = std::min(kMaxMessage + offset, std::abs(own));
    int32_t without_smallest = kMaxMessage + offset;
    size_t position = degree;
    bool odd = own < 0;
    for (size_t e = 0; e < degree; ++e) {
      const LdpcRow::Edge& edge = row.edges[e];
      const size_t at = edge.at + w < z ? edge.at + w : edge.at + w - z;
      input[e] = ws.iteration == 0 ? edge.in[at] : saturate(edge.in[at] - messages[e]);
      const int32_t magnitude = std::abs(input[e]);
      odd ^= input[e] < 0;
      if (magnitude < smallest) {
        without_smallest = smallest;
        smallest = magnitude;
        position = e;
      } else {
        without_smallest = std::min(without_smallest, magnitude);
      }
    }
    for (size_t e = 0; e < degree; ++e) {
      const int32_t others = e == position ? without_smallest : smallest;
      const int32_t magnitude = std::max(others - offset, 0);
      int32_t message = odd != (input[e] < 0) ? -magnitude : magnitude;
      if (input[e] == (odd ? -128 : 127)) {
        message = 0;
      }
      messages[e] = static_cast<int8_t>(message);
      row.edges[e].out[w] = static_cast<int8_t>(saturate(input[e] + message));
    }
  }
}

void iterate(LdpcWorkspace& ws) noexcept {
  for (size_t i = 0; i < ws.row_count; ++i) {
    update_row(ws, take_row(ws, ws.rows[i]));
  }
}

void hard_decisions(const LdpcWorkspace& ws, size_t n_bits, uint8_t* bits) noexcept {
  std::fill_n(bits, (n_bits + 7) / 8, uint8_t{0});
  const size_t z = ws.z;
  for (size_t i = 0; i < n_bits; ++i) {
    const size_t column = i / z;
    const size_t bit = i % z;
    const size_t rotation = ws.rotation[column];
    const size_t at = bit >= rotation ? bit - rotation : bit + z - rotation;
    const bool one = ws.shared[ws.buffer[column]][column][at] < 0;
    bits[i / 8] = static_cast<uint8_t>(bits[i / 8] | (one ? 0x80U >> i % 8 : 0U));
  }
}

}  // namespace

const LdpcKernels kLdpc{"scalar", iterate, hard_decisions};

}  // namespace gstack::phy::detail::scalar
