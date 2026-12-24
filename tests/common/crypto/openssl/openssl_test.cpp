// 128-NEA2 and 128-NIA2 against OpenSSL: 20 000 random packets on every path.

#include <gtest/gtest.h>
#include <openssl/evp.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "common/crypto/kernels.h"
#include "tests/common/crypto/packet_stream.h"

namespace gstack::crypto {
namespace {

using test::PacketStream;

// Not decltype(&std::fclose): glibc 2.39 gives fclose attributes, which g++ drops with a warning.
struct CloseFile {
  void operator()(std::FILE* file) const { std::fclose(file); }
};

// COUNT || BEARER || DIRECTION || 0^26, built without the code under test.
std::vector<uint8_t> prefix(const PacketStream::Packet& packet) {
  return {static_cast<uint8_t>(packet.count >> 24),
          static_cast<uint8_t>(packet.count >> 16),
          static_cast<uint8_t>(packet.count >> 8),
          static_cast<uint8_t>(packet.count),
          static_cast<uint8_t>(packet.bearer << 3 | packet.dir << 2),
          0,
          0,
          0};
}

std::vector<uint8_t> openssl_ctr(const Key128& key, const PacketStream::Packet& packet) {
  std::vector<uint8_t> counter = prefix(packet);
  counter.resize(16);
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  std::vector<uint8_t> out(packet.data.size());
  int size = 0;
  EXPECT_EQ(
      EVP_EncryptInit_ex(context.get(), EVP_aes_128_ctr(), nullptr, key.data(), counter.data()), 1);
  EXPECT_EQ(EVP_EncryptUpdate(context.get(), out.data(), &size, packet.data.data(),
                              static_cast<int>(packet.data.size())),
            1);
  EXPECT_EQ(static_cast<size_t>(size), out.size());
  return out;
}

uint32_t openssl_cmac(const Key128& key, const PacketStream::Packet& packet) {
  std::vector<uint8_t> message = prefix(packet);
  message.insert(message.end(), packet.data.begin(), packet.data.end());
  std::vector<uint8_t> tag(16);
  size_t size = 0;
  EXPECT_NE(EVP_Q_mac(nullptr, "CMAC", nullptr, "AES-128-CBC", nullptr, key.data(), Key128::size(),
                      message.data(), message.size(), tag.data(), tag.size(), &size),
            nullptr);
  EXPECT_EQ(size, tag.size());
  return uint32_t{tag[0]} << 24 | uint32_t{tag[1]} << 16 | uint32_t{tag[2]} << 8 | tag[3];
}

TEST(OpenSsl, Nea2AndNia2OnEveryPath) {
  PacketStream stream;
  size_t packets = 0;
  while (packets < PacketStream::kPackets) {
    const Key128 key = stream.next_key();
    for (size_t i = 0; i < PacketStream::kPacketsPerKey; ++i, ++packets) {
      const PacketStream::Packet packet = stream.next_packet();
      const std::vector<uint8_t> ciphertext = openssl_ctr(key, packet);
      const uint32_t mac = openssl_cmac(key, packet);
      for (const detail::AesKernels* path : detail::runnable_aes_kernels()) {
        std::vector<uint8_t> data = packet.data;
        Nea2(key, *path).crypt(packet.count, packet.bearer, packet.dir, data);
        ASSERT_EQ(data, ciphertext) << path->name << " packet " << packets;
        ASSERT_EQ(Nia2(key, *path).mac(packet.count, packet.bearer, packet.dir, packet.data), mac)
            << path->name << " packet " << packets;
      }
    }
  }
}

// openssl_reference.cpp holds what OpenSSL computes now. GSTACK_WRITE_REFERENCE=<file> writes it;
// format.sh afterwards.
TEST(OpenSsl, RecordedReferenceIsCurrent) {
  std::vector<test::OpensslReference> computed;
  PacketStream stream;
  for (size_t packets = 0; packets < PacketStream::kPackets;) {
    const Key128 key = stream.next_key();
    test::Digest nea2;
    test::Digest nia2;
    for (size_t i = 0; i < PacketStream::kPacketsPerKey; ++i, ++packets) {
      const PacketStream::Packet packet = stream.next_packet();
      nia2.add(openssl_cmac(key, packet));
      nea2.add(openssl_ctr(key, packet));
    }
    computed.push_back({nea2.value(), nia2.value()});
  }

  // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test
  if (const char* path = std::getenv("GSTACK_WRITE_REFERENCE"); path != nullptr) {
    const std::unique_ptr<std::FILE, CloseFile> file(std::fopen(path, "w"));
    ASSERT_NE(file, nullptr);
    std::fprintf(file.get(),
                 "// Written by openssl_test with GSTACK_WRITE_REFERENCE; do not edit.\n\n"
                 "#include \"tests/common/crypto/packet_stream.h\"\n\n"
                 "namespace gstack::crypto::test {\nnamespace {\n\n"
                 "constexpr OpensslReference kReference[] = {\n");
    for (const auto& r : computed) {
      std::fprintf(file.get(), "    {0x%016lx, 0x%016lx},\n", r.nea2, r.nia2);
    }
    std::fprintf(file.get(),
                 "};\n\n}  // namespace\n\n"
                 "std::span<const OpensslReference> openssl_reference() noexcept { return "
                 "kReference; }\n\n}  // namespace gstack::crypto::test\n");
    return;
  }

  const auto recorded = test::openssl_reference();
  ASSERT_EQ(recorded.size(), computed.size());
  for (size_t i = 0; i < computed.size(); ++i) {
    ASSERT_EQ(recorded[i].nea2, computed[i].nea2) << "key " << i;
    ASSERT_EQ(recorded[i].nia2, computed[i].nia2) << "key " << i;
  }
}

}  // namespace
}  // namespace gstack::crypto
