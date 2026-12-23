// Key material must be gone from the stack after use. A dead write to a dying object is what
// compilers remove first, so the test looks at the memory and not at the object.

#include <gtest/gtest.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/crypto/kernels.h"
#include "common/crypto/secret.h"
#include "common/types.h"
#include "tests/common/crypto/packet_stream.h"

namespace gstack::crypto {
namespace {

using test::from_hex;

// The compiler cannot see through the pointer: what it receives must exist in memory.
void look_at(const void* /*data*/) {}
void (*volatile use)(const void*) = look_at;

// Runs functions on a thread whose stack is memory of the test and stays readable afterwards.
class SearchableStack {
 public:
  template <class Function>
  void run(Function function) {
    pthread_attr_t attributes;
    ASSERT_EQ(pthread_attr_init(&attributes), 0);
    ASSERT_EQ(pthread_attr_setstack(&attributes, stack_.data(), stack_.size()), 0);
    pthread_t thread{};
    ASSERT_EQ(pthread_create(&thread, &attributes, start<Function>, &function), 0);
    ASSERT_EQ(pthread_join(thread, nullptr), 0);
    ASSERT_EQ(pthread_attr_destroy(&attributes), 0);
  }

  bool holds(std::span<const uint8_t> octets) const {
    return std::search(stack_.begin(), stack_.end(), octets.begin(), octets.end()) != stack_.end();
  }

 private:
  static constexpr size_t kPage = 4096;

  // The end of the thread reuses the top of the stack; the distance keeps the frames of the
  // function out of its reach.
  template <class Function>
  static void* start(void* argument) {
    std::array<uint8_t, 4 * kPage> distance = {};
    use(distance.data());
    void (*volatile call)(void*) = [](void* function) { (*static_cast<Function*>(function))(); };
    call(argument);
    use(distance.data());
    return nullptr;
  }

  // Sanitizers put their thread data on the same stack.
  std::vector<uint8_t, AlignedAllocator<uint8_t, kPage>> stack_ =
      std::vector<uint8_t, AlignedAllocator<uint8_t, kPage>>(size_t{1} << 20);
};

const std::vector<uint8_t> kKey = from_hex("2bd6459f82c5b300952c49104881ff48");

TEST(StackWipe, SearchFindsAKeyThatIsNotZeroed) {
  SearchableStack stack;
  stack.run([] {
    std::array<uint8_t, 16> copy = {};
    std::memcpy(copy.data(), kKey.data(), copy.size());
    use(copy.data());
  });
  EXPECT_TRUE(stack.holds(kKey));
}

TEST(StackWipe, SecretBytes) {
  SearchableStack stack;
  stack.run([] {
    const Key128 key(std::span<const uint8_t, 16>{kKey});
    use(key.data());
  });
  EXPECT_FALSE(stack.holds(kKey));
}

class Snow3gWipe : public testing::TestWithParam<const detail::Snow3gKernels*> {};
INSTANTIATE_TEST_SUITE_P(Crypto, Snow3gWipe, testing::ValuesIn(detail::runnable_snow3g_kernels()),
                         [](const auto& path) { return std::string(path.param->name); });

// ETSI/SAGE Document 3 v1.1 (standard_vectors.h), 3.3, test set 1: S1 to S12 after the
// initialisation, from which the key can be computed back. Two words of keystream leave them in the
// shift register.
TEST_P(Snow3gWipe, ShiftRegister) {
  constexpr std::array<std::array<uint32_t, 4>, 3> kState = {{
      {0xe003a052, 0x9241c929, 0x68d7bf8c, 0x16bf4c2a},
      {0x8def9d70, 0x32381704, 0x11dd346a, 0xe18b81ea},
      {0x77ebd4fe, 0x57ed9505, 0x0c33c0ef, 0x1a037b59},
  }};
  constexpr std::array<uint32_t, 4> kIv = {0xea024714, 0xad5c4d84, 0xdf1f9b25, 0x1c0bf45f};
  // The kernel takes K3 first, the document prints K0 first.
  const std::vector<uint8_t> key = from_hex("4881ff48952c491082c5b3002bd6459f");
  std::vector<uint8_t> keystream(8);

  SearchableStack stack;
  stack.run([&] {
    GetParam()->xor_keystream(key.data(), kIv.data(), keystream.data(), keystream.size());
  });
  EXPECT_EQ(keystream, from_hex("abee97047ac31373"));
  for (const auto& words : kState) {
    std::array<uint8_t, 16> octets = {};
    std::memcpy(octets.data(), words.data(), octets.size());
    EXPECT_FALSE(stack.holds(octets));
  }
}

}  // namespace
}  // namespace gstack::crypto
