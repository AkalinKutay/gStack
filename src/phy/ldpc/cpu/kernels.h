#pragma once

// Inner loops of the LDPC decoder and the memory they work on. Internal to ldpc/cpu/ and its tests.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/ldpc/tables/base_graph.h"

namespace gstack::phy::detail {

inline constexpr size_t kCoreRowCount = 4;
// Columns that several rows use: the information columns and the parity columns of rows 0 to 3.
inline constexpr size_t kMaxSharedColumns = 26;
inline constexpr size_t kMaxExtensionRows = kMaxGraphRows - kCoreRowCount;
// Edges to these columns: all but the last one of every later row. Base graph 1 has more of them.
inline constexpr size_t kMaxSharedEdges = kMaxGraphEdges - kMaxExtensionRows;

// Longest vector of a kernel, in checks. Behind the values of a column stands a copy of the first
// ones, so that a vector may start at any of its bits.
inline constexpr size_t kLdpcLanes = 32;
inline constexpr size_t kColumnStride = kMaxLiftingSize + kLdpcLanes;

// The magnitude of a message never exceeds this, whatever the offset is. Much larger ones would let
// the a posteriori LLRs saturate, and what a row gets back when it takes its own message out of a
// saturated value is wrong: blocks then fail at any SNR.
inline constexpr int32_t kMaxMessage = 31;

// What min-sum subtracts from every magnitude, in LLR steps (kLlrScale), chosen by simulation. Rows
// 0 to 3 always take kCoreOffset. The other rows take one step more in their first iterations than
// later on, when it costs them more than it gives. Both values are lower by one for a block with
// many weak LLRs, as retransmissions of 256QAM leave them: a message of one or two steps is then
// all that many checks have to say. Compared to the best offset for a code, this rule loses up to
// 0.1 dB.
inline constexpr uint8_t kCoreOffset = 2;
struct OffsetRule {
  uint8_t first, later;
  uint8_t iterations;  // with the first value
};
inline constexpr OffsetRule kOffsets = {2, 1, 2}, kOffsetsForWeak = {1, 0, 4};
// A block is weak if more than one in seven of the LLRs that are not 0 is 1 or -1. Where the larger
// offsets are better, above all with QPSK, it is one in eight at most.
inline constexpr size_t kWeakShare = 7;

struct alignas(kCacheLine) LdpcWorkspace {
  // A posteriori LLRs of the shared columns. A row reads a column from one buffer and writes it to
  // the other, rotated so that the bit of check w comes to position w: every store is aligned, and
  // nothing is rotated back. shared[buffer[c]][c][i] is the LLR of bit (i + rotation[c]) mod z.
  alignas(kCacheLine) int8_t shared[2][kMaxSharedColumns][kColumnStride];
  // LLRs from the channel of the parity columns of rows 4 and up. Such a column has a single edge:
  // what its row reads there never changes, and nobody needs what the row would write.
  alignas(kCacheLine) int8_t parity[kMaxExtensionRows][kMaxLiftingSize];
  // Messages of the last iteration from the checks to the shared columns. The order within a row is
  // up to the kernel.
  alignas(kCacheLine) int8_t messages[kMaxSharedEdges * kMaxLiftingSize];

  std::array<uint16_t, kMaxSharedColumns> rotation;
  std::array<uint8_t, kMaxSharedColumns> buffer;

  const BaseGraph* graph;
  const uint16_t* shifts;                   // of all edges, reduced to z
  std::array<uint8_t, kMaxGraphRows> rows;  // the active ones in the order of an iteration
  uint8_t row_count;
  uint16_t z;
  OffsetRule offsets;  // of the rows from 4 on
  uint8_t iteration;   // from 0; in the first one messages holds those of another code block
};

// The order in which an iteration goes through the rows. A row that contains one of the two columns
// that are never sent recovers its bits; a row with both of them has nothing to say before that. So
// the rows with one of them come first and those with both last, among equals those with few edges,
// whose messages are the most reliable ones. With 8 iterations and more than the core rows this is
// mostly worth 0.1 to 0.35 dB (phy.md 4.1).
inline constexpr std::array<std::array<uint8_t, kMaxGraphRows>, 2> kRowOrder = [] {
  std::array<std::array<uint8_t, kMaxGraphRows>, 2> order{};
  for (size_t g = 0; g < order.size(); ++g) {
    const BaseGraph& graph = kBaseGraphs[g];
    size_t count = 0;
    for (const uint32_t unsent : {1U, 0U, 2U}) {
      for (int degree = 1; degree <= 19; ++degree) {
        for (uint8_t row = 0; row < graph.rows; ++row) {
          uint32_t found = 0;
          for (size_t e = graph.row_begin[row]; e < graph.row_begin[row + 1]; ++e) {
            found += graph.column[e] < 2 ? 1U : 0U;
          }
          if (found == unsent && graph.row_begin[row + 1] - graph.row_begin[row] == degree) {
            order[g][count++] = row;
          }
        }
      }
    }
  }
  return order;
}();

// Edges to shared columns in the rows before this one.
[[nodiscard]] constexpr size_t shared_edges_before(const BaseGraph& graph, size_t row) noexcept {
  return graph.row_begin[row] - (row > kCoreRowCount ? row - kCoreRowCount : 0);
}

// One row of the base graph as the kernels see it: z checks, each with one bit of every column.
struct LdpcRow {
  struct Edge {
    const int8_t* in;  // in[(at + w) mod z] belongs to check w
    int8_t* out;       // out[w] does afterwards
    size_t at;
  };
  std::array<Edge, 19> edges;  // to the shared columns
  size_t degree;               // number of them
  const int8_t* parity;        // LLR of the only bit that no other row has; nullptr in rows 0 to 3
  uint8_t offset;
  int8_t* messages;  // degree * z rounded up to kLdpcLanes
};

// Looks up a row and marks its columns as written.
[[nodiscard]] GSTACK_RT inline LdpcRow take_row(LdpcWorkspace& ws, size_t row) noexcept {
  const BaseGraph& graph = *ws.graph;
  const bool extension = row >= kCoreRowCount;
  const size_t begin = graph.row_begin[row];
  const size_t z = ws.z;
  const size_t stride = (z + kLdpcLanes - 1) / kLdpcLanes * kLdpcLanes;
  // Clearing 19 edges in every row would cost time.
  LdpcRow result;  // NOLINT(cppcoreguidelines-pro-type-member-init)
  result.degree = graph.row_begin[row + 1] - begin - (extension ? 1U : 0U);
  result.parity = extension ? ws.parity[row - kCoreRowCount] : nullptr;
  result.offset = !extension                             ? kCoreOffset
                  : ws.iteration < ws.offsets.iterations ? ws.offsets.first
                                                         : ws.offsets.later;
  result.messages = ws.messages + shared_edges_before(graph, row) * stride;
  for (size_t e = 0; e < result.degree; ++e) {
    const size_t column = graph.column[begin + e];
    const size_t shift = ws.shifts[begin + e];
    const size_t from = ws.rotation[column];
    const size_t buffer = ws.buffer[column];
    result.edges[e] = {ws.shared[buffer][column], ws.shared[buffer ^ 1][column],
                       shift >= from ? shift - from : shift + z - from};
    ws.rotation[column] = static_cast<uint16_t>(shift);
    ws.buffer[column] = static_cast<uint8_t>(buffer ^ 1);
  }
  return result;
}

// The arithmetic of one check, equal in all kernels. Every row uses the results of the rows before
// it. sat: to [-128, 127]; Q_e: what the check gets from edge e, R_e: its message back; p: LLR of
// the parity bit of its own, if there is one.
//
//   Q_e = sat(L_e - R_e)                       L_e in the first iteration
//   m_e = min(kMaxMessage + offset, |Q_i| for i != e, |p|)
//   R_e = max(m_e - offset, 0), negative if an odd number of Q_i, i != e, and p is negative
//   L_e = sat(Q_e + R_e)
//
// One exception saves an instruction per edge: R_e = 0 if Q_e = 127 and an even number of all Q_i
// and p is negative, or if Q_e = -128 and an odd number is. The bit is as certain as it can be, and
// the message would only confirm that or weaken it.
struct LdpcKernels {
  const char* name;
  // Iteration number ws.iteration over the active rows.
  void (*iterate)(LdpcWorkspace& ws) noexcept;
  // Hard decisions of the first n_bits bits of the information columns: bit i is bit 7 - i % 8 of
  // byte i / 8. What stands behind the last one has no meaning, in up to kLdpcLanes / 8 + 8 bytes.
  void (*hard_decisions)(const LdpcWorkspace& ws, size_t n_bits, uint8_t* bits) noexcept;
};

namespace scalar {
extern const LdpcKernels kLdpc;
}  // namespace scalar
namespace avx2 {
extern const LdpcKernels kLdpc;
}  // namespace avx2
namespace neon {
extern const LdpcKernels kLdpc;
}  // namespace neon

// Every path that this build contains and this process may use, scalar first. For tests; the
// decoder uses the last one.
[[nodiscard]] std::span<const LdpcKernels* const> runnable_ldpc_kernels() noexcept;
[[nodiscard]] const LdpcKernels& ldpc_kernels() noexcept;

}  // namespace gstack::phy::detail
