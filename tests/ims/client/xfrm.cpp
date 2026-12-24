#include "tests/ims/client/xfrm.h"

#include <arpa/inet.h>
#include <fmt/format.h>
#include <linux/netlink.h>
#include <linux/xfrm.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <system_error>
#include <type_traits>

#include "tests/ims/client/isolation.h"

namespace gstack::ims_client {
namespace {

constexpr uint32_t kTruncatedBits = 96;  // both HMACs
constexpr uint8_t kReplayWindow = 32;    // RFC 4303, 3.4.3: at least 32
constexpr uint32_t kSaPriority = 1000;   // the smaller number wins
constexpr uint32_t kGuardPriority = 2000;
constexpr uint32_t kRequestId = 0x494D53;  // the same for all; templates name the SPI

template <class T>
std::span<const uint8_t> bytes_of(const T& value) noexcept {
  static_assert(std::is_trivially_copyable_v<T>);
  return {reinterpret_cast<const uint8_t*>(&value), sizeof(value)};
}

// UDP and TCP share the SAs (TS 33.203 V17.1.0, 7.1), so the protocol stays open. A zero address or
// port matches everything.
xfrm_selector selector(uint32_t source, uint16_t source_port, uint32_t destination,
                       uint16_t destination_port) noexcept {
  xfrm_selector out{};
  out.family = AF_INET;
  out.saddr.a4 = source;
  out.prefixlen_s = source != 0 ? 32 : 0;
  out.daddr.a4 = destination;
  out.prefixlen_d = destination != 0 ? 32 : 0;
  out.sport = htons(source_port);
  out.sport_mask = source_port != 0 ? 0xFFFF : 0;
  out.dport = htons(destination_port);
  out.dport_mask = destination_port != 0 ? 0xFFFF : 0;
  return out;
}

xfrm_lifetime_cfg unlimited() noexcept {  // the client ends the SAs itself
  xfrm_lifetime_cfg out{};
  out.soft_byte_limit = out.hard_byte_limit = XFRM_INF;
  out.soft_packet_limit = out.hard_packet_limit = XFRM_INF;
  return out;
}

std::string_view kernel_name(Integrity algorithm) noexcept {
  return algorithm == Integrity::hmac_sha1_96 ? "hmac(sha1)" : "hmac(md5)";
}

std::string_view kernel_name(Encryption algorithm) noexcept {
  switch (algorithm) {
    case Encryption::null:
      return "ecb(cipher_null)";
    case Encryption::aes_cbc:
      return "cbc(aes)";
    case Encryption::des_ede3_cbc:
      return "cbc(des3_ede)";
  }
  return {};
}

template <size_t N>
void copy_name(char (&out)[N], std::string_view name) noexcept {
  std::copy_n(name.begin(), std::min(name.size(), N - 1), out);
}

Error system_error(std::string_view what, int code) {
  return Error{code == EPERM ? Errc::permission_denied : Errc::io_error,
               fmt::format("{}: {}", what, std::generic_category().message(code))};
}

}  // namespace

std::vector<uint8_t> esp_integrity_key(Integrity algorithm, const Block& ik) {
  std::vector<uint8_t> key(ik.begin(), ik.end());
  if (algorithm == Integrity::hmac_sha1_96) key.resize(20);
  return key;
}

std::vector<uint8_t> esp_encryption_key(Encryption algorithm, const Block& ck) {
  std::vector<uint8_t> key;
  if (algorithm == Encryption::null) return key;
  key.assign(ck.begin(), ck.end());
  // CK1 || CK2 || CK1; the cipher ignores the parity bits.
  if (algorithm == Encryption::des_ede3_cbc) key.insert(key.end(), ck.begin(), ck.begin() + 8);
  return key;
}

// One netlink message: header, fixed part, attributes.
struct XfrmDatabase::Request {
  template <class T>
  Request(uint16_t type, uint16_t flags, const T& fixed) : bytes(sizeof(nlmsghdr)) {
    header.nlmsg_type = type;
    header.nlmsg_flags = static_cast<uint16_t>(NLM_F_REQUEST | NLM_F_ACK | flags);
    append(bytes_of(fixed));
  }

  void append(std::span<const uint8_t> part) {
    bytes.insert(bytes.end(), part.begin(), part.end());
    bytes.resize((bytes.size() + NLMSG_ALIGNTO - 1) / NLMSG_ALIGNTO * NLMSG_ALIGNTO);
  }

  void add(uint16_t type, std::span<const uint8_t> head, std::span<const uint8_t> tail = {}) {
    nlattr attribute{};
    attribute.nla_type = type;
    attribute.nla_len = static_cast<uint16_t>(sizeof(attribute) + head.size() + tail.size());
    std::vector<uint8_t> value(bytes_of(attribute).begin(), bytes_of(attribute).end());
    value.insert(value.end(), head.begin(), head.end());
    value.insert(value.end(), tail.begin(), tail.end());
    append(value);
  }

  nlmsghdr header{};
  std::vector<uint8_t> bytes;
};

struct XfrmDatabase::OneWay {
  uint32_t source = 0;
  uint32_t destination = 0;
  uint16_t source_port = 0;
  uint16_t destination_port = 0;
  uint32_t spi = 0;
  uint8_t direction = XFRM_POLICY_OUT;

  xfrm_selector selected() const noexcept {
    return selector(source, source_port, destination, destination_port);
  }
};

XfrmDatabase::XfrmDatabase(const std::string& ue, const std::string& pcscf)
    : ue_(inet_addr(ue.c_str())), pcscf_(inet_addr(pcscf.c_str())) {}

XfrmDatabase::~XfrmDatabase() {
  if (socket_ >= 0) close(socket_);
}

Result<void> XfrmDatabase::open() {
  if (Result<void> isolated = require_isolation(read_network_namespace()); !isolated) {
    return isolated;
  }
  socket_ = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_XFRM);
  if (socket_ < 0) return system_error("XFRM netlink socket", errno);
  return {};
}

Result<void> XfrmDatabase::exchange(Request& request) {
  request.header.nlmsg_seq = ++sequence_;
  request.header.nlmsg_len = static_cast<uint32_t>(request.bytes.size());
  std::memcpy(request.bytes.data(), &request.header, sizeof(request.header));
  sockaddr_nl kernel{};
  kernel.nl_family = AF_NETLINK;
  if (sendto(socket_, request.bytes.data(), request.bytes.size(), 0,
             reinterpret_cast<const sockaddr*>(&kernel), sizeof(kernel)) < 0) {
    return system_error("XFRM request", errno);
  }
  while (true) {
    alignas(nlmsghdr) std::array<uint8_t, 8192> reply{};
    const ssize_t size = recv(socket_, reply.data(), reply.size(), 0);
    if (size < 0 && errno == EINTR) continue;
    if (size < static_cast<ssize_t>(NLMSG_LENGTH(sizeof(nlmsgerr)))) {
      return system_error("XFRM reply", size < 0 ? errno : EPROTO);
    }
    nlmsghdr header{};
    nlmsgerr status{};
    std::memcpy(&header, reply.data(), sizeof(header));
    std::memcpy(&status, reply.data() + NLMSG_HDRLEN, sizeof(status));
    if (header.nlmsg_type != NLMSG_ERROR || header.nlmsg_seq != sequence_) continue;
    if (status.error != 0) return system_error("XFRM request", -status.error);
    return {};
  }
}

std::vector<XfrmDatabase::OneWay> XfrmDatabase::one_ways(const SaSet& sa) const {
  // The receiver chooses the SPI (RFC 4303, 2.1): spi_pc and spi_ps lead to the P-CSCF.
  return {{ue_, pcscf_, sa.ue.port_c, sa.pcscf.port_s, sa.pcscf.spi_s, XFRM_POLICY_OUT},
          {pcscf_, ue_, sa.pcscf.port_s, sa.ue.port_c, sa.ue.spi_c, XFRM_POLICY_IN},
          {ue_, pcscf_, sa.ue.port_s, sa.pcscf.port_c, sa.pcscf.spi_c, XFRM_POLICY_OUT},
          {pcscf_, ue_, sa.pcscf.port_c, sa.ue.port_s, sa.ue.spi_s, XFRM_POLICY_IN}};
}

Result<void> XfrmDatabase::add_state(const OneWay& way, const SaSet& sa, const Block& ck,
                                     const Block& ik) {
  xfrm_usersa_info info{};
  info.sel = way.selected();
  info.id.daddr.a4 = way.destination;
  info.id.spi = htonl(way.spi);
  info.id.proto = IPPROTO_ESP;
  info.saddr.a4 = way.source;
  info.lft = unlimited();
  info.reqid = kRequestId;
  info.family = AF_INET;
  info.mode = XFRM_MODE_TRANSPORT;
  info.replay_window = kReplayWindow;
  Request request(XFRM_MSG_NEWSA, NLM_F_CREATE | NLM_F_EXCL, info);

  const std::vector<uint8_t> integrity_key = esp_integrity_key(sa.integrity, ik);
  xfrm_algo_auth integrity{};
  copy_name(integrity.alg_name, kernel_name(sa.integrity));
  integrity.alg_key_len = static_cast<uint32_t>(integrity_key.size() * 8);
  integrity.alg_trunc_len = kTruncatedBits;
  request.add(XFRMA_ALG_AUTH_TRUNC, bytes_of(integrity), integrity_key);

  const std::vector<uint8_t> encryption_key = esp_encryption_key(sa.encryption, ck);
  xfrm_algo encryption{};
  copy_name(encryption.alg_name, kernel_name(sa.encryption));
  encryption.alg_key_len = static_cast<uint32_t>(encryption_key.size() * 8);
  request.add(XFRMA_ALG_CRYPT, bytes_of(encryption), encryption_key);
  return exchange(request);
}

Result<void> XfrmDatabase::add_policy(const OneWay& way) {
  xfrm_userpolicy_info policy{};
  policy.sel = way.selected();
  policy.lft = unlimited();
  policy.priority = kSaPriority;
  policy.dir = way.direction;
  policy.action = XFRM_POLICY_ALLOW;
  xfrm_user_tmpl required{};
  required.id.daddr.a4 = way.destination;
  required.id.spi = htonl(way.spi);
  required.id.proto = IPPROTO_ESP;
  required.family = AF_INET;
  required.saddr.a4 = way.source;
  required.reqid = kRequestId;
  required.mode = XFRM_MODE_TRANSPORT;
  required.aalgos = required.ealgos = required.calgos = ~0U;
  Request request(XFRM_MSG_UPDPOLICY, NLM_F_CREATE, policy);
  request.add(XFRMA_TMPL, bytes_of(required));
  return exchange(request);
}

Result<void> XfrmDatabase::install(const SaSet& sa, const Block& ck, const Block& ik) {
  for (const OneWay& way : one_ways(sa)) {
    Result<void> added = add_state(way, sa, ck, ik);
    if (added) added = add_policy(way);
    if (!added) {
      remove(sa);
      return added;
    }
  }
  return {};
}

// Failures are not reported: the entry is then already gone, e.g. with the interface's namespace.
void XfrmDatabase::remove_one_way(const OneWay& way) {
  xfrm_userpolicy_id policy{};
  policy.sel = way.selected();
  policy.dir = way.direction;
  Request policy_request(XFRM_MSG_DELPOLICY, 0, policy);
  static_cast<void>(exchange(policy_request));

  xfrm_usersa_id state{};
  state.daddr.a4 = way.destination;
  state.spi = htonl(way.spi);
  state.family = AF_INET;
  state.proto = IPPROTO_ESP;
  Request state_request(XFRM_MSG_DELSA, 0, state);
  static_cast<void>(exchange(state_request));
}

void XfrmDatabase::remove(const SaSet& sa) {
  for (const OneWay& way : one_ways(sa)) remove_one_way(way);
}

Result<void> XfrmDatabase::guard(uint16_t port) {
  for (const uint8_t direction : {XFRM_POLICY_IN, XFRM_POLICY_OUT}) {
    xfrm_userpolicy_info policy{};
    policy.sel =
        direction == XFRM_POLICY_IN ? selector(0, 0, ue_, port) : selector(ue_, port, 0, 0);
    policy.lft = unlimited();
    policy.priority = kGuardPriority;
    policy.dir = direction;
    policy.action = XFRM_POLICY_BLOCK;
    Request request(XFRM_MSG_UPDPOLICY, NLM_F_CREATE, policy);
    if (Result<void> added = exchange(request); !added) {
      unguard(port);
      return added;
    }
  }
  return {};
}

void XfrmDatabase::unguard(uint16_t port) {
  for (const uint8_t direction : {XFRM_POLICY_IN, XFRM_POLICY_OUT}) {
    xfrm_userpolicy_id policy{};
    policy.sel =
        direction == XFRM_POLICY_IN ? selector(0, 0, ue_, port) : selector(ue_, port, 0, 0);
    policy.dir = direction;
    Request request(XFRM_MSG_DELPOLICY, 0, policy);
    static_cast<void>(exchange(request));
  }
}

}  // namespace gstack::ims_client
