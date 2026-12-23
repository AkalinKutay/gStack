#pragma once

// AES modes shared by the kernel files. `Aes` supplies the block type and the rounds and comes from
// an anonymous namespace, so every instantiation stays inside its own kernel file and its flags.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

#include "common/crypto/kernels.h"

namespace gstack::crypto::detail {

// Counter mode. An Aes::Block holds one or more AES blocks side by side: Aes::kWidth octets.
template <class Aes>
class AesCtr {
  using Block = typename Aes::Block;
  static constexpr size_t kWidth = Aes::kWidth;
  static constexpr size_t kBatch = 8 * kAesBlock;

 public:
  static void ctr_xor(const uint8_t* round_keys, uint64_t nonce, uint8_t* data,
                      size_t size) noexcept {
    typename Aes::Counter counter(nonce);
    for (; size >= kBatch; data += kBatch, size -= kBatch) {
      full_batch(round_keys, counter, data, std::make_index_sequence<kBatch / kWidth>{});
    }
    if (size > kBatch / 2) {
      tail<kBatch / kWidth>(round_keys, counter, data, size);
    } else if (size > 0) {
      tail<kBatch / 2 / kWidth>(round_keys, counter, data, size);
    }
  }

 private:
  // Index packs instead of loops: g++ keeps the blocks in registers without unrolling flags.
  template <size_t... I>
  static void full_batch(const uint8_t* round_keys, typename Aes::Counter& counter, uint8_t* data,
                         std::index_sequence<I...> /*blocks*/) noexcept {
    Block keystream[sizeof...(I)] = {(static_cast<void>(I), counter.next())...};
    Aes::encrypt(round_keys, keystream);
    (xor_block(data + I * kWidth, keystream[I]), ...);
  }

  template <size_t N>
  static void tail(const uint8_t* round_keys, typename Aes::Counter& counter, uint8_t* data,
                   size_t size) noexcept {
    Block keystream[N];
    for (Block& block : keystream) {
      block = counter.next();
    }
    Aes::encrypt(round_keys, keystream);
    size_t i = 0;
    for (; size >= kWidth; ++i, data += kWidth, size -= kWidth) {
      xor_block(data, keystream[i]);
    }
    if (size > 0) {
      xor_partial(data, keystream[i], size);
    }
  }

  // Fewer than kWidth octets, in pieces that shrink. Padding the data to a whole block instead
  // would load that block right after storing it in parts, which stalls.
  static void xor_partial(uint8_t* data, Block keystream, size_t size) noexcept {
    alignas(kWidth) uint8_t pad[kWidth];
    Aes::store(pad, keystream);
    size_t at = 0;
    for (; size - at >= 8; at += 8) {
      xor_word<uint64_t>(data + at, pad + at);
    }
    if ((size & 4) != 0) {
      xor_word<uint32_t>(data + at, pad + at);
      at += 4;
    }
    for (; at < size; ++at) {
      data[at] = static_cast<uint8_t>(data[at] ^ pad[at]);
    }
  }

  template <class Word>
  static void xor_word(uint8_t* data, const uint8_t* pad) noexcept {
    Word a = 0;
    Word b = 0;
    std::memcpy(&a, data, sizeof(Word));
    std::memcpy(&b, pad, sizeof(Word));
    a ^= b;
    std::memcpy(data, &a, sizeof(Word));
  }

  static void xor_block(uint8_t* data, Block keystream) noexcept {
    Aes::store(data, Aes::exclusive_or(Aes::load(data), keystream));
  }
};

template <class Aes>
class AesCbcMac {
  using Block = typename Aes::Block;

 public:
  static uint32_t cbc_mac(const uint8_t* round_keys, const CbcMacJob& job) noexcept {
    Block state[1] = {Aes::zero()};
    if (job.has_first) {
      state[0] = Aes::load(job.first);
      Aes::encrypt(round_keys, state);
    }
    const uint8_t* body = job.body;
    for (size_t i = 0; i < job.body_blocks; ++i, body += kAesBlock) {
      state[0] = Aes::exclusive_or(state[0], Aes::load(body));
      Aes::encrypt(round_keys, state);
    }
    state[0] = add_last(state[0], job);
    Aes::encrypt(round_keys, state);
    return Aes::first_word(state[0]);
  }

  // Four chains side by side. A chain with no blocks left runs on a zero block and its result is
  // dropped: four chains take about as long as one, so padding the short ones costs nothing.
  static void cbc_mac4(const uint8_t* round_keys, const CbcMacJob* jobs, uint32_t* macs) noexcept {
    alignas(16) static constexpr uint8_t kIdle[kAesBlock] = {};
    Block lane[4] = {Aes::load(jobs[0].first), Aes::load(jobs[1].first), Aes::load(jobs[2].first),
                     Aes::load(jobs[3].first)};
    Aes::encrypt(round_keys, lane);

    Block state[4];
    const uint8_t* next[4];
    size_t stride[4];
    size_t left[4];
    for (size_t i = 0; i < 4; ++i) {
      state[i] = jobs[i].has_first ? lane[i] : Aes::zero();
      left[i] = jobs[i].body_blocks;
      next[i] = left[i] > 0 ? jobs[i].body : kIdle;
      stride[i] = left[i] > 0 ? kAesBlock : 0;
    }

    for (;;) {
      size_t steps = SIZE_MAX;
      for (size_t i = 0; i < 4; ++i) {
        if (left[i] > 0 && left[i] < steps) {
          steps = left[i];
        }
      }
      if (steps == SIZE_MAX) {
        break;
      }

      for (size_t i = 0; i < 4; ++i) {
        lane[i] = state[i];
      }
      absorb4(round_keys, lane, next, stride, steps, std::make_index_sequence<4>{});
      for (size_t i = 0; i < 4; ++i) {
        if (left[i] == 0) {
          continue;
        }
        state[i] = lane[i];
        left[i] -= steps;
        if (left[i] == 0) {
          next[i] = kIdle;
          stride[i] = 0;
        }
      }
    }

    for (size_t i = 0; i < 4; ++i) {
      lane[i] = add_last(state[i], jobs[i]);
    }
    Aes::encrypt(round_keys, lane);
    for (size_t i = 0; i < 4; ++i) {
      macs[i] = Aes::first_word(lane[i]);
    }
  }

 private:
  template <size_t... I>
  static void absorb4(const uint8_t* round_keys, Block (&lane)[4], const uint8_t* (&next)[4],
                      const size_t (&stride)[4], size_t steps,
                      std::index_sequence<I...> /*lanes*/) noexcept {
    for (; steps > 0; --steps) {
      ((lane[I] = Aes::exclusive_or(lane[I], Aes::load(next[I])), next[I] += stride[I]), ...);
      Aes::encrypt(round_keys, lane);
    }
  }

  static Block add_last(Block state, const CbcMacJob& job) noexcept {
    return Aes::exclusive_or(state, Aes::exclusive_or(Aes::load(job.last), Aes::load(job.subkey)));
  }
};

}  // namespace gstack::crypto::detail
