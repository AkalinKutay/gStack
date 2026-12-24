// The MAC PDU from the air against the second reading of the standard in the unit tests, and the
// writer with whatever sizes the input gives. The sanitizers watch the memory.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>

#include "common/types.h"
#include "ran/mac/pdu/dl_pdu.h"
#include "ran/mac/pdu/ul_pdu.h"
#include "tests/ran/mac_pdu/reference.h"

namespace {

using namespace gstack::ran;

void check_reader(std::span<const uint8_t> pdu) {
  static const reference::Direction uplink = reference::uplink();
  const reference::Pdu expected = reference::split(pdu, uplink);
  UlPduReader reader(pdu);
  size_t n = 0;
  for (UlSubPdu sub{}; reader.next(sub); ++n) {
    GSTACK_ASSERT(n < expected.subs.size() && sub.lcid == expected.subs[n].lcid &&
                  sub.offset == expected.subs[n].offset &&
                  sub.len == expected.subs[n].payload.size());
    GSTACK_ASSERT(sub.offset <= pdu.size() && sub.len <= pdu.size() - sub.offset);
  }
  GSTACK_ASSERT(n == expected.subs.size());
  const UlPduEnd end = reader.end();
  GSTACK_ASSERT((end == UlPduEnd::ReservedLcid) == (expected.end == "reserved"));
  GSTACK_ASSERT((end == UlPduEnd::UnsupportedLcid) == (expected.end == "unsupported"));
  GSTACK_ASSERT((end == UlPduEnd::BadLength) == (expected.end == "length"));
  GSTACK_ASSERT((end == UlPduEnd::TooManySubPdus) == (expected.end == "too many"));

  const UlControl control = read_ul_control(pdu);
  GSTACK_ASSERT(control.end == end);
  GSTACK_ASSERT(!control.ccch || control.ccch->len == 6 || control.ccch->len == 8);
  if (control.bsr) {
    std::array<uint8_t, kMaxLcg> priority{};
    std::copy_n(pdu.begin(), std::min(pdu.size(), priority.size()), priority.begin());
    const BufferStatus status = buffer_status(*control.bsr, priority);
    int n_known = 0;
    for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
      const bool known = (status.known >> lcg & 1) != 0;
      const bool reported = (control.bsr->lcg_mask >> lcg & 1) != 0;
      GSTACK_ASSERT(status.bytes[lcg] == 0 || (known && reported));
      n_known += known && reported ? 1 : 0;
    }
    GSTACK_ASSERT(n_known == control.bsr->n_sizes);
  }
}

// Two octets for the size of the TB, then three for every SDU: its LCID and its size.
void check_writer(std::span<const uint8_t> input) {
  static const reference::Direction downlink = reference::downlink();
  if (input.size() < 2) {
    return;
  }
  const size_t size = (size_t{input[0]} << 8 | input[1]) % 1500;
  const auto tb = std::make_unique<uint8_t[]>(size);
  DlPduWriter writer({tb.get(), size});
  size_t n = 0;
  for (input = input.subspan(2); input.size() >= 3; input = input.subspan(3)) {
    const std::span<uint8_t> space = writer.sdu_space();
    const size_t bytes =
        space.empty() ? 0 : (size_t{input[1]} << 8 | input[2]) % (space.size() + 1);
    std::fill_n(space.begin(), bytes, input[2]);
    writer.commit_sdu(input[0] % 33, bytes);
    n += bytes != 0 ? 1 : 0;
  }
  writer.finish();
  const reference::Pdu pdu = reference::split({tb.get(), size}, downlink);
  GSTACK_ASSERT(pdu.subs.size() == n && pdu.end_offset == writer.bytes_used());
  for (const reference::SubPdu& sub : pdu.subs) {
    GSTACK_ASSERT(sub.long_format == (sub.payload.size() >= 256));
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> input(data, size);
  check_reader(input);
  check_writer(input);
  return 0;
}
