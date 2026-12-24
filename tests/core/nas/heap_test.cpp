// No heap while a message is processed (core-network.md 2.2): counts the calls of operator new.

#include <gtest/gtest.h>

#include <cstdlib>
#include <new>

#include "core/nas/pco.h"
#include "core/nas/qos.h"
#include "tests/core/nas/support.h"

namespace {
thread_local size_t allocations = 0;

void* counted(size_t size) {
  ++allocations;
  if (void* const memory = std::malloc(size == 0 ? 1 : size)) {
    return memory;
  }
  throw std::bad_alloc();
}

// Not inlined: next to a call of operator new, g++ -O1 takes a bare free() for the wrong function.
[[gnu::noinline]] void release(void* memory) noexcept { std::free(memory); }
}  // namespace

void* operator new(size_t size) { return counted(size); }
void* operator new[](size_t size) { return counted(size); }
void operator delete(void* memory) noexcept { release(memory); }
void operator delete[](void* memory) noexcept { release(memory); }
void operator delete(void* memory, size_t) noexcept { release(memory); }
void operator delete[](void* memory, size_t) noexcept { release(memory); }

namespace gstack::core::nas::test {
namespace {

template <class Message>
size_t decode_and_encode(Decoded<Message> (*decode)(BytesView) noexcept, BytesView pdu,
                         std::span<uint8_t> out) {
  const Decoded<Message> decoded = decode(pdu);
  if (!decoded) {
    return 0;
  }
  return std::visit([&](const auto& message) { return encode(message, out).value(); },
                    *decoded.message);
}

TEST(NasHeap, DecoderAndEncoderDoNotAllocate) {
  const std::vector<Vector> vectors = read_vectors();
  Bytes out(4096);
  size_t encoded = 0;
  const size_t before = allocations;
  for (const Vector& vector : vectors) {
    encoded += decode_and_encode(decode_uplink_mm, vector.pdu, out) > 0 ? 1U : 0U;
    encoded += decode_and_encode(decode_downlink_mm, vector.pdu, out) > 0 ? 1U : 0U;
    encoded += decode_and_encode(decode_uplink_sm, vector.pdu, out) > 0 ? 1U : 0U;
    encoded += decode_and_encode(decode_downlink_sm, vector.pdu, out) > 0 ? 1U : 0U;
    // Broken messages take the error paths.
    for (size_t size = 0; size < vector.pdu.size(); size += 3) {
      static_cast<void>(
          network_reaction(decode_uplink_mm(BytesView(vector.pdu).first(size)).error));
      static_cast<void>(decode_downlink_sm(BytesView(vector.pdu).first(size)));
    }
  }
  EXPECT_EQ(allocations - before, 0U);
  EXPECT_EQ(encoded, vectors.size() + 2) << "both status messages have two directions";

  // The counter counts.
  const Bytes one(1);
  EXPECT_GT(allocations, before);
}

// Contents of the elements that the message decoder leaves to the procedures: read all of them, and
// encode what was read. Returns the size of the coding, or 0 if a part is wrong.
size_t read_and_encode_rules(BytesView contents, Direction from, std::span<uint8_t> out) {
  QosRuleReader reader(contents, from);
  StaticVector<QosRule, 2> rules;
  QosRule rule;
  bool correct = true;
  for (QosParse result = reader.next(rule); result != QosParse::end; result = reader.next(rule)) {
    correct = result == QosParse::ok && correct && rules.try_push_back(rule);
  }
  return correct ? encode_qos_rules(rules, from, out).value() : 0;
}
size_t read_and_encode_flows(BytesView contents, Direction from, std::span<uint8_t> out) {
  QosFlowReader reader(contents, from);
  StaticVector<QosFlowDescription, 2> flows;
  QosFlowDescription flow;
  bool correct = true;
  for (QosParse result = reader.next(flow); result != QosParse::end; result = reader.next(flow)) {
    correct = result == QosParse::ok && correct && flows.try_push_back(flow);
  }
  return correct ? encode_qos_flow_descriptions(flows, from, out).value() : 0;
}
size_t read_and_encode_pco(BytesView contents, Direction from, std::span<uint8_t> out) {
  PcoReader reader({contents}, from);
  StaticVector<PcoUnit, 8> units;
  PcoUnit unit;
  while (reader.next(unit)) {
    units.push_back(unit);
  }
  return reader.ok() ? encode_pco(units, from, out).value() : 0;
}

TEST(NasHeap, ReadersAndEncodersOfContentsDoNotAllocate) {
  struct Case {
    size_t (*read_and_encode)(BytesView, Direction, std::span<uint8_t>);
    Bytes contents;
  };
  const std::vector<Case> cases = {
      // Two rules; every kind of filter component that has a coding
      {read_and_encode_rules,
       from_hex("01 0006 31 31 01 01 ff 01"
                "02 0041 22 13 14 10 0a2e0003 ffffffff 11 0a2e0002 ffffffff 30 11"
                "2f 26 21 20010db8000000000000000000000001 40 41 1388 1389 50 1388 60 01020304"
                "70 b8 fc 80 0abcde 0a 02")},
      {read_and_encode_flows,
       from_hex("02 20 47 01 01 01 02 03 01 002a 03 03 01 002b 04 03 01 0040 05 03 01 03e8"
                "06 02 07d0 07 01 60  03 40 00")},
      {read_and_encode_pco, from_hex("80 000d 04 08080808 000c 04 0a2e0001 0010 02 0578")},
  };
  for (const Case& item : cases) {
    Bytes out(item.contents.size());
    for (const Direction from : {Direction::ul, Direction::dl}) {
      const size_t before = allocations;
      const size_t size = item.read_and_encode(item.contents, from, out);
      // Broken contents take the error paths.
      size_t broken = 0;
      for (size_t cut = 1; cut < item.contents.size(); ++cut) {
        broken +=
            item.read_and_encode(BytesView(item.contents).first(cut), from, out) == 0 ? 1U : 0U;
      }
      EXPECT_EQ(allocations - before, 0U);
      EXPECT_EQ(size, item.contents.size());
      EXPECT_GT(broken, item.contents.size() / 2);
    }
    EXPECT_GT(item.read_and_encode(item.contents, Direction::dl, out), 0U);
    EXPECT_EQ(out, item.contents);
  }
}

TEST(NasHeap, AppendAllocatesOnce) {
  Bytes out(7);
  const size_t before = allocations;
  ASSERT_TRUE(append(RegistrationReject{.eap_message = filler(0, 500)}, out));
  EXPECT_EQ(allocations - before, 1U);
}

// What a message may take on the stack of core-ctrl
static_assert(sizeof(Decoded<UplinkMm>) <= 2048);
static_assert(sizeof(Decoded<DownlinkMm>) <= 4096);
static_assert(sizeof(Decoded<UplinkSm>) <= 1024);
static_assert(sizeof(Decoded<DownlinkSm>) <= 1024);
static_assert(sizeof(QosRule) <= 4096);

}  // namespace
}  // namespace gstack::core::nas::test
