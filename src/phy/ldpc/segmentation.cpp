#include "phy/ldpc/segmentation.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "phy/common/limits.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/tables/base_graph.h"

namespace gstack::phy {
namespace {

static_assert(std::endian::native == std::endian::little);

constexpr uint32_t kCbCrcBits = 24;

// K_b of TS 38.212 V17.13.0 5.2.2; b: bits of the TB with its CRC.
constexpr uint32_t filled_columns(uint8_t base_graph, uint32_t b) noexcept {
  if (base_graph == 1) {
    return 22;
  }
  return b > 640 ? 10 : b > 560 ? 9 : b > 192 ? 8 : 6;
}

constexpr uint32_t smallest_lifting_size(uint32_t columns, uint32_t bits) noexcept {
  uint32_t smallest = kMaxLiftingSize;
  for (const uint16_t z : kLiftingSizes.z) {
    if (columns * z >= bits && z < smallest) {
      smallest = z;
    }
  }
  return smallest;
}

// The parity bits, first one most significant, behind the first `at` bits. All bits from there on
// are 0 before; writes four bytes.
void put_parity(uint32_t parity, CrcType type, uint8_t* bytes, size_t at) noexcept {
  const uint32_t bits = parity << (32 - crc_length(type) - at % 8);
  for (size_t i = 0; i < 4; ++i) {
    bytes[at / 8 + i] = static_cast<uint8_t>(bytes[at / 8 + i] | bits >> (24 - 8 * i));
  }
}

}  // namespace

std::optional<LdpcSegmentation> segment(uint8_t base_graph, uint32_t tb_bytes,
                                        uint32_t tbs_lbrm_bytes) noexcept {
  if ((base_graph != 1 && base_graph != 2) || tb_bytes == 0 ||
      tb_bytes > kMaxCb * kMaxLdpcInfoBits / 8) {
    return std::nullopt;
  }
  const uint32_t largest = base_graph == 1 ? 8448 : 3840;  // K_cb
  const uint32_t a = 8 * tb_bytes;
  const uint32_t b = a + crc_length(tb_crc_type(a));
  const uint32_t blocks =
      b <= largest ? 1 : (b + largest - kCbCrcBits - 1) / (largest - kCbCrcBits);
  if (blocks > kMaxCb || b % blocks != 0) {
    return std::nullopt;
  }
  const uint32_t out_bits = b / blocks;
  const uint32_t info_bits = out_bits + (blocks > 1 ? kCbCrcBits : 0);
  const uint32_t z = smallest_lifting_size(filled_columns(base_graph, b), info_bits);

  const BaseGraph& graph = kBaseGraphs[base_graph - 1];
  uint32_t n_cb = (graph.columns - 2U) * z;
  if (tbs_lbrm_bytes != 0) {
    // N_ref = floor(TBS_LBRM / (C * 2/3))
    const uint64_t n_ref = uint64_t{tbs_lbrm_bytes} * 8 * 3 / (uint64_t{2} * blocks);
    n_cb = static_cast<uint32_t>(std::min<uint64_t>(n_cb, n_ref));
    if (n_cb < (graph.info_columns + 2U) * z) {
      return std::nullopt;
    }
  }
  return LdpcSegmentation{.tb_bits = a,
                          .base_graph = base_graph,
                          .n_blocks = static_cast<uint8_t>(blocks),
                          .lifting_size = static_cast<uint16_t>(z),
                          .n_cb = static_cast<uint16_t>(n_cb),
                          .info_bits = static_cast<uint16_t>(info_bits),
                          .filler_bits = static_cast<uint16_t>(graph.info_columns * z - info_bits),
                          .out_bits = static_cast<uint16_t>(out_bits),
                          .crc = blocks > 1 ? CbCrc::Crc24B
                                 : a > 3824 ? CbCrc::Crc24A
                                            : CbCrc::Crc16};
}

void code_block(const LdpcSegmentation& segmentation, const uint8_t* tb, uint32_t tb_crc, size_t r,
                LdpcInfoBits& c) noexcept {
  const CrcType tb_crc_kind = tb_crc_type(segmentation.tb_bits);
  const bool last = r + 1 == segmentation.n_blocks;
  const size_t from_tb = segmentation.out_bits - (last ? crc_length(tb_crc_kind) : size_t{0});

  alignas(kCacheLine) std::array<uint8_t, sizeof(LdpcInfoBits)> bytes{};
  const size_t first = r * segmentation.out_bits;
  tb += first / 8;
  if (const size_t left = first % 8; left == 0) {
    std::memcpy(bytes.data(), tb, (from_tb + 7) / 8);
  } else {
    // No size of TS 38.214 V17.16.0 5.1.3.2 gets here.
    for (size_t i = 0; 8 * i < from_tb; ++i) {
      const uint32_t next = 8 * (i + 1) < left + from_tb ? tb[i + 1] : 0;
      bytes[i] = static_cast<uint8_t>((uint32_t{tb[i]} << 8 | next) >> (8 - left));
    }
  }
  if (const size_t rest = from_tb % 8; rest != 0) {
    bytes[from_tb / 8] = static_cast<uint8_t>(bytes[from_tb / 8] & ~(0xFFU >> rest));
  }
  if (last) {
    put_parity(tb_crc, tb_crc_kind, bytes.data(), from_tb);
  }
  if (segmentation.crc == CbCrc::Crc24B) {
    put_parity(crc(CrcType::Crc24B, bytes.data(), segmentation.out_bits), CrcType::Crc24B,
               bytes.data(), segmentation.out_bits);
  }
  std::memcpy(c.words.data(), bytes.data(), sizeof(c));
  for (uint64_t& word : c.words) {
    word = __builtin_bswap64(word);
  }
}

}  // namespace gstack::phy
