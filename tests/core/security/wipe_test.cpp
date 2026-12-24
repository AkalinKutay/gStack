// Keys must be gone from the memory of the module after use: from its frames on the stack and from
// every block that it, or OpenSSL for it, returns to the heap. The test looks at the memory,
// because compilers drop writes to objects that die.

#include <gtest/gtest.h>
#include <malloc.h>
#include <openssl/crypto.h>
#include <pthread.h>

#include <cstdlib>
#include <cstring>
#include <new>

#include "core/security/ecies.h"
#include "core/security/key_hierarchy.h"
#include "core/security/openssl_memory.h"
#include "core/security/tuak/keccak.h"
#include "tests/core/security/support.h"

namespace {

using gstack::core::Bytes;
using gstack::core::BytesView;

struct Secret {
  const char* name;
  Bytes octets;
  size_t freed_with_it = 0;  // blocks
};

// What freed blocks are searched for; one thread at most runs while it is set.
std::vector<Secret>* watched = nullptr;
size_t searched_blocks = 0;

bool contains(BytesView memory, BytesView secret) {
  return std::search(memory.begin(), memory.end(), secret.begin(), secret.end()) != memory.end();
}

void search_and_free(void* block) {
  if (watched != nullptr && block != nullptr) {
    ++searched_blocks;
    const BytesView memory(static_cast<const uint8_t*>(block), malloc_usable_size(block));
    for (Secret& secret : *watched) {
      secret.freed_with_it += contains(memory, secret.octets) ? 1U : 0U;
    }
  }
  std::free(block);
}

}  // namespace

void* operator new(size_t size) {
  void* block = std::malloc(size == 0 ? 1 : size);
  if (block == nullptr) {
    throw std::bad_alloc();
  }
  return block;
}
void* operator new(size_t size, const std::nothrow_t& /*tag*/) noexcept {
  return std::malloc(size == 0 ? 1 : size);
}
void operator delete(void* block) noexcept { search_and_free(block); }
void operator delete(void* block, size_t /*size*/) noexcept { search_and_free(block); }

namespace gstack::core {
namespace {

// Before the first test, as the process does it at its start.
class ZeroOpensslMemory : public testing::Environment {
 public:
  void SetUp() override { ASSERT_TRUE(security::zero_openssl_memory()); }
};
const testing::Environment* const kEnvironment =
    testing::AddGlobalTestEnvironment(new ZeroOpensslMemory);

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
  bool holds(BytesView secret) const { return contains(stack_, secret); }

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
  AlignedVector<uint8_t> stack_ = AlignedVector<uint8_t>(size_t{1} << 20);
};

// Runs the function with its frames on `stack` and counts the freed blocks that hold a secret.
template <class Function>
void search(std::vector<Secret>& secrets, SearchableStack& stack, Function function) {
  watched = &secrets;
  searched_blocks = 0;
  stack.run(function);
  watched = nullptr;
}

// In both octet orders: TUAK and the integers of OpenSSL keep the last octet first.
template <class Function>
void expect_wiped(std::vector<Secret> secrets, Function function) {
  for (size_t i = 0, size = secrets.size(); i < size; ++i) {
    const Bytes& octets = secrets[i].octets;
    secrets.push_back({secrets[i].name, Bytes(octets.rbegin(), octets.rend())});
  }
  SearchableStack stack;
  search(secrets, stack, function);
  for (const Secret& secret : secrets) {
    EXPECT_EQ(secret.freed_with_it, 0U) << secret.name;
    EXPECT_FALSE(stack.holds(secret.octets)) << secret.name;
  }
}

template <size_t N>
Bytes octets(const crypto::SecretBytes<N>& secret) {
  return {secret.data(), secret.data() + N};
}

template <class Key>
Key key(uint8_t first) {
  Key out;
  for (size_t i = 0; i < out.size(); ++i) {
    out.data()[i] = static_cast<uint8_t>(first + 7 * i);
  }
  return out;
}

TEST(Wipe, TheSearchFindsKeysThatAreLeft) {
  std::vector<Secret> secrets = {{"key", octets(key<Key128>(1))}};
  const Bytes& secret = secrets[0].octets;
  SearchableStack stack;
  search(secrets, stack, [&] {
    const Bytes heap = secret;
    use(heap.data());
    std::array<uint8_t, 16> copy{};
    std::copy(secret.begin(), secret.end(), copy.begin());
    use(copy.data());
  });
  EXPECT_EQ(secrets[0].freed_with_it, 1U);
  EXPECT_TRUE(stack.holds(secret));
}

// Every block of OpenSSL comes past the search, and it is zeroed before.
TEST(Wipe, OpensslMemory) {
  const Bytes secret = octets(key<Key128>(5));
  std::vector<Secret> secrets = {{"block", secret}};
  SearchableStack stack;
  search(secrets, stack, [&] {
    void* const block = OPENSSL_malloc(secret.size());
    ASSERT_NE(block, nullptr);
    std::memcpy(block, secret.data(), secret.size());
    use(block);
    OPENSSL_free(block);
  });
  EXPECT_EQ(searched_blocks, 1U) << "OpenSSL has other memory functions";
  EXPECT_EQ(secrets[0].freed_with_it, 0U);

  search(secrets, stack, [&] {
    auto* block = static_cast<uint8_t*>(OPENSSL_realloc(nullptr, secret.size()));
    ASSERT_NE(block, nullptr);
    std::memcpy(block, secret.data(), secret.size());
    block = static_cast<uint8_t*>(OPENSSL_realloc(block, 1000));
    ASSERT_NE(block, nullptr);
    EXPECT_TRUE(std::equal(secret.begin(), secret.end(), block)) << "larger";
    block = static_cast<uint8_t*>(OPENSSL_realloc(block, 7));
    ASSERT_NE(block, nullptr);
    EXPECT_TRUE(std::equal(block, block + 7, secret.begin())) << "smaller";
    EXPECT_EQ(OPENSSL_realloc(block, 0), nullptr);
    OPENSSL_free(nullptr);
  });
  EXPECT_EQ(searched_blocks, 3U);
  EXPECT_EQ(secrets[0].freed_with_it, 0U);
}

void expect_aka_wiped(const AkaKeys& keys) {
  const Rand rand{{1, 2, 3}};
  const AkaVector expected = make_aka(keys).value()->generate(rand, 33, 0x8000);
  const Bytes k(keys.k.bytes().begin(), keys.k.bytes().end());
  const Bytes opc(keys.opc.bytes().begin(), keys.opc.bytes().end());
  expect_wiped({{"K", k},
                {"OPc", opc},
                {"CK", octets(expected.ck)},
                {"IK", octets(expected.ik)},
                {"AK", octets(expected.ak)}},
               [&] {
                 const Result<std::unique_ptr<AkaAlgorithm>> aka = make_aka(keys);
                 const AkaVector vector = aka.value()->generate(rand, 33, 0x8000);
                 use(&vector);
                 const ResyncResult result = aka.value()->resync(rand, {});
                 use(&result);
               });
}

TEST(Wipe, Milenage) {
  AkaKeys keys;
  ASSERT_TRUE(keys.k.assign(key<Key128>(10).bytes()) && keys.opc.assign(key<Key128>(90).bytes()));
  expect_aka_wiped(keys);
}

TEST(Wipe, Tuak) {
  AkaKeys keys;
  keys.kind = AkaKind::tuak;
  keys.tuak_iterations = 2;
  ASSERT_TRUE(keys.k.assign(key<Key256>(10).bytes()) && keys.opc.assign(key<Key256>(90).bytes()));
  expect_aka_wiped(keys);
}

// The state before the last chi and iota gives the output away.
TEST(Wipe, KeccakRounds) {
  security::KeccakState in{};
  for (size_t i = 0; i < in.size(); ++i) {
    in[i] = 0x0123456789ABCDEF * (i + 1);
  }
  security::KeccakState out = in;
  security::keccak_f1600(out);
  out[0] ^= 0x8000000080008008;  // RC[23], TS 35.231 V17.0.0 Annex C
  // chi inverted on the first row, for each bit of the lanes
  std::array<uint64_t, 5> before_chi{};
  for (unsigned z = 0; z < 64; ++z) {
    for (unsigned row = 0; row < 32; ++row) {
      const auto bit = [&](size_t x) { return row >> (x % 5) & 1; };
      bool fits = true;
      for (size_t x = 0; x < 5; ++x) {
        fits = fits && (bit(x) ^ ((bit(x + 1) ^ 1) & bit(x + 2))) == (out[x] >> z & 1);
      }
      for (size_t x = 0; fits && x < 5; ++x) {
        before_chi[x] |= uint64_t{bit(x)} << z;
      }
    }
  }
  Bytes octets(16);
  std::memcpy(octets.data(), before_chi.data(), octets.size());
  expect_wiped({{"state before chi", octets}}, [&] {
    security::KeccakState state = in;
    security::keccak_f1600(state);
    use(state.data());
  });
}

TEST(Wipe, KeyHierarchy) {
  const Key128 ck = key<Key128>(3);
  const Key128 ik = key<Key128>(70);
  const std::array<uint8_t, 6> sqn{1, 2, 3, 4, 5, 6};
  const Rand rand{{9}};
  const Bytes res(8, 0x42);
  const std::string_view snn = "5G:mnc001.mcc001.3gppnetwork.org";
  const Supi supi{"001010000000001"};
  const Key256 kausf = derive_kausf(ck, ik, snn, sqn);
  const Key128 res_star = derive_res_star(ck, ik, snn, rand, res);
  const Key256 kseaf = derive_kseaf(kausf, snn);
  const Key256 kamf = derive_kamf(kseaf, supi, 0);
  expect_wiped({{"CK", octets(ck)},
                {"IK", octets(ik)},
                {"K_AUSF", octets(kausf)},
                {"RES*", octets(res_star)},
                {"K_SEAF", octets(kseaf)},
                {"K_AMF", octets(kamf)}},
               [&] {
                 const Key256 a = derive_kausf(ck, ik, snn, sqn);
                 const Key128 r = derive_res_star(ck, ik, snn, rand, res);
                 const Key128 h = derive_hres_star(rand, r);
                 const Key256 s = derive_kseaf(a, snn);
                 const Key256 m = derive_kamf(s, supi, 0);
                 use(&a);
                 use(&r);
                 use(&h);
                 use(&s);
                 use(&m);
               });
}

TEST(Wipe, NasSecurityContext) {
  const Key256 kamf = key<Key256>(17);
  expect_wiped({{"K_AMF", octets(kamf)},
                {"K_NASenc", octets(security::derive_nas_ciphering_key(kamf, CipherAlg::nea2))},
                {"K_NASint", octets(security::derive_nas_integrity_key(kamf, IntegrityAlg::nia2))},
                {"K_gNB", octets(security::derive_kgnb(kamf, 0))}},
               [&] {
                 NasSecurityContext context(1, kamf, IntegrityAlg::nia2, CipherAlg::nea2);
                 NasPduBuffer buffer;
                 buffer.data.assign(NasPduBuffer::kHeadroom + 40, 0);
                 use(context.protect(buffer, SecurityHeader::integrity_ciphered).value().data());
                 const Key256 kgnb = context.derive_kgnb(0);
                 use(&kgnb);
                 NasSecurityContext moved = std::move(context);
                 use(&moved);
               });
}

TEST(Wipe, Ecies) {
  const std::vector<test::Vector> all = test::vectors("ecies");
  ASSERT_EQ(all.size(), 4U);
  for (const test::Vector& v : all) {
    const auto profile = static_cast<security::EciesProfile>(v["scheme"].at(0));
    const auto private_key = test::fixed<Key256>(v["private_key"]);
    const Bytes output =
        test::operator+(test::operator+(v["public_key"], v["ciphertext"]), v["mac"]);
    ASSERT_TRUE(security::ecies_decrypt(profile, private_key, output)) << v;
    expect_wiped({{"private key", v["private_key"]},
                  {"shared secret", v["shared"]},
                  {"encryption key", v["enc_key"]},
                  {"MAC key", v["mac_key"]}},
                 [&] {
                   const Result<Bytes> plaintext =
                       security::ecies_decrypt(profile, private_key, output);
                   use(&plaintext);
                 });
  }
}

}  // namespace
}  // namespace gstack::core
