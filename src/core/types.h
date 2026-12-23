#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "common/crypto/secret.h"
#include "common/result.h"
#include "common/types.h"

namespace gstack::core {

// Identifiers of different kinds do not convert into each other.
template <class Tag, class T>
struct Id {
  T value{};
  friend constexpr bool operator==(const Id&, const Id&) = default;
};
using Bytes = std::vector<uint8_t>;          // owning; control plane only
using BytesView = std::span<const uint8_t>;  // valid during the call only
// Zeroed when they die; the time of == does not depend on the values.
using Key128 = crypto::Key128;
using Key256 = crypto::Key256;

// Secret of at most N octets (K, OPc, RES), treated like Key128.
template <size_t N>
class SecretBuffer {
 public:
  // false: longer than N; nothing changes then
  [[nodiscard]] bool assign(BytesView octets) noexcept {
    if (octets.size() > N) {
      return false;
    }
    std::copy(octets.begin(), octets.end(), octets_.data());
    resize(octets.size());
    return true;
  }
  // New octets are 0.
  void resize(size_t size) noexcept {
    GSTACK_ASSERT(size <= N);
    if (size < size_) {
      crypto::secure_zero(octets_.data() + size, size_ - size);
    }
    size_ = size;
  }
  size_t size() const noexcept { return size_; }
  std::span<uint8_t> bytes() noexcept { return {octets_.data(), size_}; }
  BytesView bytes() const noexcept { return {octets_.data(), size_}; }
  friend bool operator==(const SecretBuffer& a, const SecretBuffer& b) noexcept {
    return crypto::ct_equal(a.bytes(), b.bytes());
  }

 private:
  crypto::SecretBytes<N> octets_;
  size_t size_ = 0;
};

// Events of core-ctrl. Eight notifications go through it, posted by the side that makes them:
// on_af_event, rule_report, on_ims_state, n1n2_failed, sm_context_released, deregister,
// on_downlink_data and on_error_indication (core-network.md 8.2).
class EventQueue {
 public:
  virtual ~EventQueue() = default;
  // Runs `event` after the current call has returned, in the order of post(), and before the next
  // epoll event. It must own what it uses: views and references of the caller are gone by then.
  virtual void post(std::function<void()> event) = 0;
};

struct Supi {
  std::string imsi;  // 6 to 15 digits
  friend bool operator==(const Supi&, const Supi&) = default;
};
struct PlmnId {
  std::string mcc, mnc;  // 3 digits; 2 or 3 digits
  friend bool operator==(const PlmnId&, const PlmnId&) = default;
};
// TS 23.003 2.2B
struct Suci {
  PlmnId home;
  std::string routing_indicator;  // 1 to 4 digits
  uint8_t scheme = 0;             // 0: null, 1: profile A, 2: profile B
  uint8_t key_id = 0;
  Bytes output;  // null scheme: MSIN digits (BCD)
};
using SuciOrSupi = std::variant<Suci, Supi>;

struct SNssai {
  static constexpr uint32_t kNoSd = 0xFFFFFF;
  uint8_t sst = 1;
  uint32_t sd = kNoSd;
  friend constexpr bool operator==(const SNssai&, const SNssai&) = default;
};
struct PduSessionKey {
  Supi supi;
  uint8_t pdu_session_id = 0;  // 1 to 15
  friend bool operator==(const PduSessionKey&, const PduSessionKey&) = default;
};

struct Ipv4 {
  uint32_t addr = 0;  // host byte order; 0: any
  friend constexpr bool operator==(const Ipv4&, const Ipv4&) = default;
};
struct GtpTunnel {
  Ipv4 address;
  uint32_t teid = 0;
};
struct BitRates {
  uint64_t dl = 0, ul = 0;  // bit/s
};

using Qfi = uint8_t;  // 1 to 63
struct Arp {
  uint8_t priority = 15;
  bool can_preempt = false, preemptable = false;
};
struct GbrRates {
  BitRates gfbr, mfbr;
};
struct QosFlow {
  Qfi qfi = 0;
  uint8_t five_qi = 9;
  Arp arp;
  std::optional<GbrRates> gbr;  // mandatory for a GBR flow
};

// NAS coding, TS 24.501 9.11.4.11
enum class PduSessionType : uint8_t {
  ipv4 = 1,
  ipv6 = 2,
  ipv4v6 = 3,
  unstructured = 4,
  ethernet = 5
};
// The order is the coding of session.up_integrity and up_ciphering in udm/schema.sql.
enum class UpSecurityPolicy : uint8_t { required, preferred, not_needed };
struct UpSecurity {
  UpSecurityPolicy integrity = UpSecurityPolicy::not_needed, ciphering = UpSecurityPolicy::required;
};

enum class Direction : uint8_t { ul, dl };
// As seen by the UE; a field that is 0 does not filter.
struct SdfFilter {
  Ipv4 remote_ip;
  uint8_t protocol = 0;      // 17: UDP
  uint16_t remote_port = 0;  // UL only
  uint16_t local_port = 0;   // DL only
};

struct Rand {
  std::array<uint8_t, 16> v{};
};
struct Auts {
  std::array<uint8_t, 14> v{};  // SQN_MS xor AK* || MAC-S
};
struct Autn {
  std::array<uint8_t, 16> v{};  // SQN xor AK || AMF || MAC-A
};
struct ResyncInfo {
  Rand rand;
  Auts auts;
};

}  // namespace gstack::core
