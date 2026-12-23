#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "core/security/api.h"
#include "core/security/key_hierarchy.h"

namespace gstack::core {

namespace {

// Clauses are those of TS 24.501 V17.18.1.

constexpr uint8_t kEpd5gmm = 0x7E;  // TS 24.007 V17.5.0 11.2.3.1.1A
constexpr size_t kPlainHeader = 3;  // 9.1.1: EPD, security header type, message type
constexpr size_t kMacOffset = 2;    // 9.1.1, figure 9.1.1.2
constexpr size_t kSequenceNumberOffset = 6;
constexpr uint8_t kNasConnection = 0x01;  // BEARER of 3GPP access: TS 33.501 V17.16.0 6.4.2.2
constexpr uint8_t kUplink = 0;            // DIRECTION: TS 33.501 D.2.1.1
constexpr uint8_t kDownlink = 1;

constexpr uint32_t kMaxCount = 0xFFFFFF;  // 4.4.3.1: 24 bits
// "Close" to the wrap (4.4.3.5). One accepted message can move the UL COUNT by 256; the new AKA
// must end before the last one.
constexpr uint32_t kRekeyCount = kMaxCount - 0x3FF;

static_assert(static_cast<uint8_t>(CipherAlg::nea1) ==
                  static_cast<uint8_t>(crypto::CipherAlgorithm::kNea1) &&
              static_cast<uint8_t>(CipherAlg::nea2) ==
                  static_cast<uint8_t>(crypto::CipherAlgorithm::kNea2));
static_assert(static_cast<uint8_t>(IntegrityAlg::nia1) ==
                  static_cast<uint8_t>(crypto::IntegrityAlgorithm::kNia1) &&
              static_cast<uint8_t>(IntegrityAlg::nia2) ==
                  static_cast<uint8_t>(crypto::IntegrityAlgorithm::kNia2));

bool is_ciphered(SecurityHeader header) {
  return header == SecurityHeader::integrity_ciphered ||
         header == SecurityHeader::integrity_ciphered_new_context;
}

template <class T>
T& alive(const std::unique_ptr<T>& state) noexcept {
  GSTACK_ASSERT(state != nullptr && "moved-from NasSecurityContext");
  return *state;
}

}  // namespace

struct NasSecurityContext::State {
  // Its own inverse.
  void crypt(uint32_t count, uint8_t direction, std::span<uint8_t> data) const {
    std::visit(
        [&](const auto& algorithm) { algorithm.crypt(count, kNasConnection, direction, data); },
        cipher);
  }
  // The MAC covers the sequence number and the message behind it (4.4.3.3).
  uint32_t mac(uint32_t count, uint8_t direction, BytesView pdu) const {
    return std::visit(
        [&](const auto& algorithm) {
          return algorithm.mac(count, kNasConnection, direction,
                               pdu.subspan(kSequenceNumberOffset));
        },
        integrity_algorithm);
  }
  // With NIA0 the counts wrap, there is no replay protection and nobody checks the MAC: 4.4.3.2,
  // 4.4.3.5, TS 33.501 D.1.
  bool null_integrity() const { return integrity == IntegrityAlg::nia0; }
  uint32_t next(uint32_t count) const {
    return null_integrity() ? (count + 1) & kMaxCount : count + 1;
  }

  uint8_t ngksi;
  IntegrityAlg integrity;
  CipherAlg ciphering;
  Key256 kamf;
  crypto::AnyIntegrity integrity_algorithm;
  crypto::AnyCipher cipher;
  uint32_t next_dl_count = 0;  // kMaxCount + 1: all are used
  uint32_t next_ul_count = 0;  // the lowest one that no accepted message had
  uint32_t last_ul_count = 0;
};

Result<UnprotectedNas> open_unverified(std::span<uint8_t> pdu) {
  if (pdu.size() < kPlainHeader || pdu[0] != kEpd5gmm) {
    return Error{Errc::parse_error, "not a 5GMM message"};
  }
  const auto type = static_cast<uint8_t>(pdu[1] & 0x0F);
  if (type > static_cast<uint8_t>(SecurityHeader::integrity_ciphered_new_context)) {
    return Error{Errc::parse_error, "reserved security header type"};
  }
  UnprotectedNas nas;
  nas.header = static_cast<SecurityHeader>(type);
  nas.plain = pdu;
  if (nas.header != SecurityHeader::plain) {
    if (pdu.size() < NasPduBuffer::kHeadroom + kPlainHeader) {
      return Error{Errc::parse_error, "truncated security protected 5GMM message"};
    }
    nas.plain = pdu.subspan(NasPduBuffer::kHeadroom);
  }
  return nas;
}

NasSecurityContext::NasSecurityContext(uint8_t ngksi, const Key256& kamf, IntegrityAlg integrity,
                                       CipherAlg ciphering)
    : state_(std::make_unique<State>(
          State{ngksi, integrity, ciphering, kamf,
                crypto::make_integrity(static_cast<crypto::IntegrityAlgorithm>(integrity),
                                       security::derive_nas_integrity_key(kamf, integrity)),
                crypto::make_cipher(static_cast<crypto::CipherAlgorithm>(ciphering),
                                    security::derive_nas_ciphering_key(kamf, ciphering))})) {}
NasSecurityContext::NasSecurityContext(NasSecurityContext&&) noexcept = default;
NasSecurityContext& NasSecurityContext::operator=(NasSecurityContext&&) noexcept = default;
NasSecurityContext::~NasSecurityContext() = default;

Result<BytesView> NasSecurityContext::protect(NasPduBuffer& buffer, SecurityHeader header) {
  State& state = alive(state_);
  const std::span<uint8_t> pdu(buffer.data);
  GSTACK_ASSERT(pdu.size() > NasPduBuffer::kHeadroom && "no message behind the headroom");
  GSTACK_ASSERT(std::all_of(pdu.begin(), pdu.begin() + NasPduBuffer::kHeadroom,
                            [](uint8_t octet) { return octet == 0; }) &&
                "the buffer was protected before");
  GSTACK_ASSERT(header != SecurityHeader::plain && "a plain message needs no protect()");
  // Table 9.3.1, NOTE 2
  GSTACK_ASSERT(header != SecurityHeader::integrity_ciphered_new_context &&
                "only SECURITY MODE COMPLETE, an uplink message, has this header");
  const uint32_t count = state.next_dl_count;
  if (count > kMaxCount) {
    return Error{Errc::out_of_range, "the DL NAS COUNT would wrap"};
  }
  state.next_dl_count = state.next(count);

  // 4.4.4.1: the MAC is that of the ciphered message.
  if (is_ciphered(header)) {
    state.crypt(count, kDownlink, pdu.subspan(NasPduBuffer::kHeadroom));
  }
  pdu[0] = kEpd5gmm;
  pdu[1] = static_cast<uint8_t>(header);
  pdu[kSequenceNumberOffset] = static_cast<uint8_t>(count);
  const uint32_t mac = state.mac(count, kDownlink, pdu);
  for (size_t i = 0; i < 4; ++i) {
    pdu[kMacOffset + i] = static_cast<uint8_t>(mac >> (24 - 8 * i));
  }
  return BytesView(pdu);
}

Result<UnprotectedNas> NasSecurityContext::unprotect(std::span<uint8_t> pdu) {
  State& state = alive(state_);
  Result<UnprotectedNas> opened = open_unverified(pdu);
  if (!opened || opened.value().header == SecurityHeader::plain) {
    return opened;
  }
  // The lowest COUNT with this sequence number that was not accepted before (4.4.3.1): the MAC of a
  // replayed message does not fit to it.
  uint32_t count = (state.next_ul_count & ~0xFFU) | pdu[kSequenceNumberOffset];
  if (count < state.next_ul_count) {
    count += 0x100;
  }
  if (state.null_integrity()) {
    count &= kMaxCount;
  } else {
    uint32_t received = 0;
    for (size_t i = 0; i < 4; ++i) {
      received = received << 8 | pdu[kMacOffset + i];
    }
    if (count > kMaxCount || !crypto::ct_equal(state.mac(count, kUplink, pdu), received)) {
      return opened;
    }
  }
  state.last_ul_count = count;
  state.next_ul_count = state.next(count);

  UnprotectedNas& nas = opened.value();
  nas.integrity_verified = true;
  nas.ul_count = count;
  if (is_ciphered(nas.header)) {
    state.crypt(count, kUplink, pdu.subspan(NasPduBuffer::kHeadroom));
  }
  return opened;
}

Bytes NasSecurityContext::decipher_container(BytesView value, uint32_t ul_count) const {
  Bytes plain(value.begin(), value.end());
  alive(state_).crypt(ul_count, kUplink, plain);
  return plain;
}

Key256 NasSecurityContext::derive_kgnb(uint32_t ul_nas_count) const {
  return security::derive_kgnb(alive(state_).kamf, ul_nas_count);
}

uint8_t NasSecurityContext::ngksi() const noexcept { return alive(state_).ngksi; }
IntegrityAlg NasSecurityContext::integrity() const noexcept { return alive(state_).integrity; }
CipherAlg NasSecurityContext::ciphering() const noexcept { return alive(state_).ciphering; }
uint32_t NasSecurityContext::last_ul_count() const noexcept { return alive(state_).last_ul_count; }

bool NasSecurityContext::needs_rekey() const noexcept {
  const State& state = alive(state_);
  // 4.4.3.5: no new AKA for a context with NIA0
  return !state.null_integrity() &&
         std::max(state.next_dl_count, state.next_ul_count) >= kRekeyCount;
}

}  // namespace gstack::core
