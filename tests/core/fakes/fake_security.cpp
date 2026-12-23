#include "tests/core/fakes/fake_security.h"

#include <algorithm>
#include <utility>

#include "tests/core/fakes/toy_hash.h"

namespace gstack::core {

using fakes::fake_security;
using fakes::ToyHash;

namespace {

constexpr uint8_t kEpd5gmm = 0x7E;  // TS 24.007 11.2.3.1.1A
constexpr uint32_t kCountMask = 0xFFFFFF;
// A new AKA takes a few messages; TS 24.501 4.4.3.5 leaves the distance open.
constexpr uint32_t kRekeyCount = kCountMask - 0xFF;

// ---- NAS: layout of TS 24.501 9.1.1 ----

struct NasKeys {
  Key256 kamf;
  IntegrityAlg integrity;
  CipherAlg ciphering;
};

bool is_ciphered(SecurityHeader header) {
  return header == SecurityHeader::integrity_ciphered ||
         header == SecurityHeader::integrity_ciphered_new_context;
}

// Its own inverse.
void apply_cipher(const NasKeys& keys, uint32_t count, bool downlink, std::span<uint8_t> data) {
  if (keys.ciphering == CipherAlg::nea0) {
    return;
  }
  const ToyHash stream = ToyHash("nas cipher")
                             .add(keys.kamf)
                             .add_number(static_cast<uint8_t>(keys.ciphering))
                             .add_number(count)
                             .add_number(downlink ? 1 : 0);
  for (size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<uint8_t>(data[i] ^ stream.octet(i));
  }
}

// `covered` starts with the sequence number (TS 24.501 4.4.3.3).
std::array<uint8_t, 4> nas_mac(const NasKeys& keys, uint32_t count, bool downlink,
                               BytesView covered) {
  if (keys.integrity == IntegrityAlg::nia0) {
    return {};
  }
  return ToyHash("nas mac")
      .add(keys.kamf)
      .add_number(static_cast<uint8_t>(keys.integrity))
      .add_number(count)
      .add_number(downlink ? 1 : 0)
      .add(covered)
      .digest<4>();
}

// `pdu`: room for the header, then the plain message.
void protect_nas(const NasKeys& keys, uint32_t count, bool downlink, SecurityHeader header,
                 std::span<uint8_t> pdu) {
  const std::span<uint8_t> covered = pdu.subspan(6);
  covered[0] = static_cast<uint8_t>(count);
  if (is_ciphered(header)) {
    apply_cipher(keys, count, downlink, covered.subspan(1));
  }
  const std::array<uint8_t, 4> mac = nas_mac(keys, count, downlink, covered);
  pdu[0] = kEpd5gmm;
  pdu[1] = static_cast<uint8_t>(header);
  std::copy(mac.begin(), mac.end(), pdu.begin() + 2);
}

struct OpenedNas {
  std::span<uint8_t> plain;
  SecurityHeader header;
  bool verified;
  uint32_t count;
};

Result<OpenedNas> parse_nas(std::span<uint8_t> pdu) {
  constexpr size_t kPlainHeader = 3;  // EPD, security header type, message type
  if (pdu.size() < kPlainHeader || pdu[0] != kEpd5gmm) {
    return Error{Errc::parse_error, "not a 5GMM message"};
  }
  const auto type = static_cast<uint8_t>(pdu[1] & 0x0F);
  if (type > static_cast<uint8_t>(SecurityHeader::integrity_ciphered_new_context)) {
    return Error{Errc::parse_error, "reserved security header type"};
  }
  const auto header = static_cast<SecurityHeader>(type);
  if (header == SecurityHeader::plain) {
    return OpenedNas{pdu, header, false, 0};
  }
  if (pdu.size() < NasPduBuffer::kHeadroom + kPlainHeader) {
    return Error{Errc::parse_error, "truncated security protected message"};
  }
  return OpenedNas{pdu.subspan(NasPduBuffer::kHeadroom), header, false, 0};
}

// Deciphers in place, but only if the MAC is right. next_count: lowest COUNT not accepted yet.
Result<OpenedNas> unprotect_nas(const NasKeys& keys, uint32_t next_count, bool downlink,
                                std::span<uint8_t> pdu) {
  Result<OpenedNas> parsed = parse_nas(pdu);
  if (!parsed || parsed.value().header == SecurityHeader::plain) {
    return parsed;
  }
  OpenedNas& nas = parsed.value();
  // Always above the last accepted COUNT, so a replayed message fails (TS 24.501 4.4.3.1).
  uint32_t count = (next_count & ~0xFFU) | pdu[6];
  if (count < next_count) {
    count += 0x100;
  }
  count &= kCountMask;
  const std::array<uint8_t, 4> mac = nas_mac(keys, count, downlink, pdu.subspan(6));
  nas.count = count;
  nas.verified =
      keys.integrity == IntegrityAlg::nia0 || std::equal(mac.begin(), mac.end(), pdu.begin() + 2);
  if (nas.verified && is_ciphered(nas.header)) {
    apply_cipher(keys, count, downlink, nas.plain);
  }
  return parsed;
}

// ---- AKA ----

std::array<uint8_t, 6> xor_sqn(Sqn sqn, const std::array<uint8_t, 6>& mask) {
  std::array<uint8_t, 6> out{};
  for (size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<uint8_t>((sqn >> (40 - 8 * i)) ^ mask[i]);
  }
  return out;
}

ToyHash aka_hash(std::string_view function, const AkaKeys& keys, const Rand& rand) {
  return ToyHash(function)
      .add_number(static_cast<uint8_t>(keys.kind))
      .add(keys.k.bytes())
      .add(keys.opc.bytes())
      .add_number(keys.tuak_iterations)
      .add(rand.v);
}

// ---- SUCI ----

constexpr size_t kSuciMacSize = 8;

ToyHash suci_hash(std::string_view label, const HomeNetworkKey& key) {
  return ToyHash(label).add_number(key.key_id).add_number(key.scheme).add(key.private_key);
}

// Digit 1 in bits 1 to 4, the odd last one is followed by 0xF: TS 24.501 figure 9.11.3.4.3a and
// table 9.11.3.4.1.
Bytes pack_digits(std::string_view digits) {
  Bytes out;
  for (size_t i = 0; i < digits.size(); i += 2) {
    const auto low = static_cast<unsigned>(digits[i] - '0');
    const unsigned high = i + 1 < digits.size() ? static_cast<unsigned>(digits[i + 1] - '0') : 0xF;
    out.push_back(static_cast<uint8_t>(high << 4 | low));
  }
  return out;
}

std::optional<std::string> unpack_digits(BytesView packed) {
  std::string digits;
  for (size_t i = 0; i < packed.size(); ++i) {
    const unsigned low = packed[i] & 0x0F;
    const unsigned high = packed[i] >> 4;
    const bool odd_end = high == 0xF && i + 1 == packed.size();
    if (low > 9 || (high > 9 && !odd_end)) {
      return std::nullopt;
    }
    digits += static_cast<char>('0' + low);
    if (!odd_end) {
      digits += static_cast<char>('0' + high);
    }
  }
  return digits;
}

}  // namespace

// ---- core/security/api.h ----

Result<std::unique_ptr<AkaAlgorithm>> make_aka(const AkaKeys& keys) {
  if (std::optional<Error> fault = fake_security().make_aka.next()) {
    return *std::move(fault);
  }
  const bool milenage = keys.kind == AkaKind::milenage;
  const bool sizes = milenage
                         ? keys.k.size() == 16 && keys.opc.size() == 16
                         : (keys.k.size() == 16 || keys.k.size() == 32) && keys.opc.size() == 32;
  const bool res =
      milenage ? keys.res_len == 8 : keys.res_len == 4 || keys.res_len == 8 || keys.res_len == 16;
  if (!sizes || !res || keys.tuak_iterations == 0) {
    return Error{Errc::invalid_argument, "key, OPc or RES length"};
  }
  return std::unique_ptr<AkaAlgorithm>(std::make_unique<fakes::FakeAka>(keys));
}

Result<Supi> deconceal(const Suci& suci, std::span<const HomeNetworkKey> keys) {
  fake_security().deconcealed.push_back(suci);
  if (std::optional<Error> fault = fake_security().deconceal.next()) {
    return *std::move(fault);
  }
  Bytes msin = suci.output;
  if (suci.scheme != 0) {
    const auto key = std::find_if(keys.begin(), keys.end(), [&](const HomeNetworkKey& k) {
      return k.key_id == suci.key_id && k.scheme == suci.scheme;
    });
    if (key == keys.end()) {
      return Error{Errc::not_found, "no home network key for the SUCI"};
    }
    if (msin.size() < kSuciMacSize) {
      return Error{Errc::parse_error, "scheme output too short"};
    }
    const size_t size = msin.size() - kSuciMacSize;
    const Bytes mac(msin.begin() + static_cast<std::ptrdiff_t>(size), msin.end());
    msin.resize(size);
    const auto expected = suci_hash("suci mac", *key).add(msin).digest<kSuciMacSize>();
    if (!std::equal(mac.begin(), mac.end(), expected.begin())) {
      return Error{Errc::permission_denied, "wrong MAC tag in the SUCI"};
    }
    const ToyHash stream = suci_hash("suci cipher", *key);
    for (size_t i = 0; i < size; ++i) {
      msin[i] = static_cast<uint8_t>(msin[i] ^ stream.octet(i));
    }
  }
  const std::optional<std::string> digits = unpack_digits(msin);
  if (!digits || digits->empty()) {
    return Error{Errc::parse_error, "the MSIN is not made of digits"};
  }
  return Supi{suci.home.mcc + suci.home.mnc + *digits};
}

Key256 derive_kausf(const Key128& ck, const Key128& ik, std::string_view snn,
                    std::span<const uint8_t, 6> sqn_xor_ak) {
  return ToyHash("kausf").add(ck).add(ik).add(snn).add(sqn_xor_ak).secret<32>();
}

Key128 derive_res_star(const Key128& ck, const Key128& ik, std::string_view snn, const Rand& rand,
                       BytesView res) {
  return ToyHash("res*").add(ck).add(ik).add(snn).add(rand.v).add(res).secret<16>();
}

Key128 derive_hres_star(const Rand& rand, const Key128& res_star) {
  return ToyHash("hres*").add(rand.v).add(res_star).secret<16>();
}

Key256 derive_kseaf(const Key256& kausf, std::string_view snn) {
  return ToyHash("kseaf").add(kausf).add(snn).secret<32>();
}

Key256 derive_kamf(const Key256& kseaf, const Supi& supi, uint16_t abba) {
  return ToyHash("kamf").add(kseaf).add(supi.imsi).add_number(abba).secret<32>();
}

Result<UnprotectedNas> open_unverified(std::span<uint8_t> pdu) {
  const Result<OpenedNas> parsed = parse_nas(pdu);
  if (!parsed) {
    return parsed.error();
  }
  return UnprotectedNas{parsed.value().plain, parsed.value().header, false, 0};
}

struct NasSecurityContext::State {
  NasKeys keys;
  uint8_t ngksi;
  uint32_t dl_count;
  uint32_t next_ul_count;
  uint32_t last_ul_count;
};

NasSecurityContext::NasSecurityContext(uint8_t ngksi, const Key256& kamf, IntegrityAlg integrity,
                                       CipherAlg ciphering)
    : state_(std::make_unique<State>(State{{kamf, integrity, ciphering},
                                           ngksi,
                                           fake_security().first_nas_count,
                                           fake_security().first_nas_count,
                                           fake_security().first_nas_count})) {}
NasSecurityContext::NasSecurityContext(NasSecurityContext&&) noexcept = default;
NasSecurityContext& NasSecurityContext::operator=(NasSecurityContext&&) noexcept = default;
NasSecurityContext::~NasSecurityContext() = default;

Result<BytesView> NasSecurityContext::protect(NasPduBuffer& buffer, SecurityHeader header) {
  GSTACK_ASSERT(state_ != nullptr && "moved-from NasSecurityContext");
  GSTACK_ASSERT(buffer.data.size() > NasPduBuffer::kHeadroom && "no message behind the headroom");
  GSTACK_ASSERT(std::all_of(buffer.data.begin(), buffer.data.begin() + NasPduBuffer::kHeadroom,
                            [](uint8_t octet) { return octet == 0; }) &&
                "the buffer was protected before");
  GSTACK_ASSERT(header != SecurityHeader::plain && "a plain message needs no protect()");
  // TS 24.501 table 9.3.1, NOTE 2
  GSTACK_ASSERT(header != SecurityHeader::integrity_ciphered_new_context &&
                "only SECURITY MODE COMPLETE, an uplink message, has this header");
  if (std::optional<Error> fault = fake_security().protect.next()) {
    return *std::move(fault);
  }
  if (state_->dl_count > kCountMask) {
    return Error{Errc::out_of_range, "the DL NAS COUNT would wrap"};
  }
  const uint32_t count = state_->dl_count++;
  const std::span<uint8_t> pdu(buffer.data);
  const std::span<uint8_t> plain = pdu.subspan(NasPduBuffer::kHeadroom);
  fake_security().nas.push_back(
      {true, state_->ngksi, header, count, true, Bytes(plain.begin(), plain.end())});
  protect_nas(state_->keys, count, true, header, pdu);
  return BytesView(pdu);
}

Result<UnprotectedNas> NasSecurityContext::unprotect(std::span<uint8_t> pdu) {
  GSTACK_ASSERT(state_ != nullptr && "moved-from NasSecurityContext");
  if (std::optional<Error> fault = fake_security().unprotect.next()) {
    return *std::move(fault);
  }
  const Result<OpenedNas> opened = unprotect_nas(state_->keys, state_->next_ul_count, false, pdu);
  if (!opened) {
    return opened.error();
  }
  const OpenedNas& nas = opened.value();
  if (nas.verified) {
    state_->last_ul_count = nas.count;
    state_->next_ul_count = nas.count + 1;
  }
  fake_security().nas.push_back({false, state_->ngksi, nas.header, nas.count, nas.verified,
                                 Bytes(nas.plain.begin(), nas.plain.end())});
  return UnprotectedNas{nas.plain, nas.header, nas.verified, nas.count};
}

Bytes NasSecurityContext::decipher_container(BytesView value, uint32_t ul_count) const {
  GSTACK_ASSERT(state_ != nullptr && "moved-from NasSecurityContext");
  Bytes plain(value.begin(), value.end());
  apply_cipher(state_->keys, ul_count, false, plain);
  return plain;
}

Key256 NasSecurityContext::derive_kgnb(uint32_t ul_nas_count) const {
  GSTACK_ASSERT(state_ != nullptr && "moved-from NasSecurityContext");
  return ToyHash("kgnb").add(state_->keys.kamf).add_number(ul_nas_count).secret<32>();
}

uint8_t NasSecurityContext::ngksi() const noexcept { return state_->ngksi; }
IntegrityAlg NasSecurityContext::integrity() const noexcept { return state_->keys.integrity; }
CipherAlg NasSecurityContext::ciphering() const noexcept { return state_->keys.ciphering; }
uint32_t NasSecurityContext::last_ul_count() const noexcept { return state_->last_ul_count; }
bool NasSecurityContext::needs_rekey() const noexcept {
  return state_->dl_count >= kRekeyCount || state_->next_ul_count >= kRekeyCount;
}

namespace fakes {

FakeSecurity& fake_security() {
  static FakeSecurity instance;
  return instance;
}

AkaVector FakeAka::generate(const Rand& rand, Sqn sqn, AmfField amf_field) const {
  fake_security().generated.push_back({keys_.k, rand, sqn, amf_field});
  AkaVector vector;
  // As in the real functions only the MAC depends on SQN and AMF.
  vector.mac_a = aka_hash("f1", keys_, rand).add_number(sqn).add_number(amf_field).digest<8>();
  const auto res = aka_hash("f2", keys_, rand).digest<16>();
  vector.res.resize(keys_.res_len);
  std::copy_n(res.begin(), keys_.res_len, vector.res.bytes().begin());
  vector.ck = aka_hash("f3", keys_, rand).secret<16>();
  vector.ik = aka_hash("f4", keys_, rand).secret<16>();
  vector.ak = aka_hash("f5", keys_, rand).secret<6>();
  return vector;
}

Auts FakeAka::make_auts(const Rand& rand, Sqn sqn_ms) const {
  const auto concealed = xor_sqn(sqn_ms, aka_hash("f5*", keys_, rand).digest<6>());
  const auto mac_s = aka_hash("f1*", keys_, rand).add_number(sqn_ms).digest<8>();
  Auts auts;
  std::copy(concealed.begin(), concealed.end(), auts.v.begin());
  std::copy(mac_s.begin(), mac_s.end(), auts.v.begin() + concealed.size());
  return auts;
}

ResyncResult FakeAka::resync(const Rand& rand, const Auts& auts) const {
  fake_security().resyncs.push_back({keys_.k, {rand, auts}});
  const auto ak = aka_hash("f5*", keys_, rand).digest<6>();
  Sqn sqn_ms = 0;
  for (size_t i = 0; i < ak.size(); ++i) {
    sqn_ms = sqn_ms << 8 | static_cast<uint8_t>(auts.v[i] ^ ak[i]);
  }
  return {sqn_ms, make_auts(rand, sqn_ms).v == auts.v};
}

Suci conceal(const Supi& supi, const PlmnId& home, const HomeNetworkKey& key) {
  const std::string prefix = home.mcc + home.mnc;
  GSTACK_ASSERT(supi.imsi.starts_with(prefix) && "the SUPI is not from this home network");
  Suci suci{home, "0", key.scheme, key.key_id,
            pack_digits(std::string_view(supi.imsi).substr(prefix.size()))};
  if (key.scheme != 0) {
    const ToyHash stream = suci_hash("suci cipher", key);
    for (size_t i = 0; i < suci.output.size(); ++i) {
      suci.output[i] = static_cast<uint8_t>(suci.output[i] ^ stream.octet(i));
    }
    const auto mac = suci_hash("suci mac", key).add(suci.output).digest<kSuciMacSize>();
    suci.output.insert(suci.output.end(), mac.begin(), mac.end());
  }
  return suci;
}

FakeNasUe::FakeNasUe(const Key256& kamf, IntegrityAlg integrity, CipherAlg ciphering)
    : kamf_(kamf), integrity_(integrity), ciphering_(ciphering) {}

Bytes FakeNasUe::protect(BytesView plain, SecurityHeader header) {
  Bytes pdu(NasPduBuffer::kHeadroom + plain.size());
  std::copy(plain.begin(), plain.end(), pdu.begin() + NasPduBuffer::kHeadroom);
  protect_nas({kamf_, integrity_, ciphering_}, ul_count_++, false, header, pdu);
  return pdu;
}

std::optional<FakeNasUe::Received> FakeNasUe::unprotect(BytesView pdu) {
  Bytes copy(pdu.begin(), pdu.end());
  const Result<OpenedNas> opened =
      unprotect_nas({kamf_, integrity_, ciphering_}, dl_count_, true, copy);
  if (!opened) {
    return std::nullopt;
  }
  const OpenedNas& nas = opened.value();
  if (nas.verified) {
    dl_count_ = nas.count + 1;
  }
  return Received{nas.header, nas.verified, nas.count, Bytes(nas.plain.begin(), nas.plain.end())};
}

Bytes FakeNasUe::cipher_container(BytesView plain) const {
  Bytes value(plain.begin(), plain.end());
  apply_cipher({kamf_, integrity_, ciphering_}, ul_count_, false, value);
  return value;
}

}  // namespace fakes
}  // namespace gstack::core
