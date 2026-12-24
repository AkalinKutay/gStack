#include "ran/gtpu/n3_port.h"

#include <linux/sock_diag.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "common/gtpu/gtpu.h"
#include "common/log/log.h"
#include "common/metrics/metrics.h"
#include "common/types.h"
#include "ran/gtpu/path_table.h"
#include "ran/gtpu/socket_address.h"
#include "ran/gtpu/tunnel_table.h"

namespace gstack::ran {
namespace {

using n3::PathTable;
using n3::SocketAddress;
using n3::Tunnel;
using n3::TunnelTable;

constexpr size_t kBatch = 32;  // ran-protocols.md 11

// Where the SDU of a G-PDU with nothing but a PDU Session Container starts in its block (9.1), and
// what stays free behind an SDU.
constexpr size_t kSduOffset = 128;
constexpr size_t kDatagramOffset = kSduOffset - gtpu::kGPduHeaderBytes;
constexpr size_t kMacBytes = 4;
// The longest SDU, 9000 (TS 38.323 V17.5.0 4.3.1), with a long chain of extension headers.
constexpr size_t kMaxDatagramBytes = 9216;
constexpr size_t kMaxSduBytes = kMaxDatagramBytes - gtpu::kGPduHeaderBytes;

constexpr uint64_t kSecondUs = 1'000'000;

struct Counters {
  // n3_rx_dropped{...}
  metrics::Counter& malformed = metrics::counter("n3_rx_dropped", "malformed");
  metrics::Counter& unsupported = metrics::counter("n3_rx_dropped", "unsupported");
  metrics::Counter& extension = metrics::counter("n3_rx_dropped", "extension");
  metrics::Counter& too_long = metrics::counter("n3_rx_dropped", "too_long");
  metrics::Counter& unknown_teid = metrics::counter("n3_rx_dropped", "unknown_teid");
  metrics::Counter& old_teid = metrics::counter("n3_rx_dropped", "old_teid");  // old generation
  metrics::Counter& no_qfi = metrics::counter("n3_rx_dropped", "no_qfi");      // no DL container
  metrics::Counter& no_data = metrics::counter("n3_rx_dropped", "no_data");
  metrics::Counter& no_buffer = metrics::counter("n3_rx_dropped", "no_buffer");
  metrics::Counter& socket_full = metrics::counter("n3_rx_dropped", "socket_full");
  metrics::Counter& rx_error = metrics::counter("n3_rx_errors");

  // n3_rx_signalling{...}
  metrics::Counter& echo_request = metrics::counter("n3_rx_signalling", "echo_request");
  metrics::Counter& echo_response = metrics::counter("n3_rx_signalling", "echo_response");
  metrics::Counter& error_indication = metrics::counter("n3_rx_signalling", "error_indication");
  metrics::Counter& end_marker = metrics::counter("n3_rx_signalling", "end_marker");
  metrics::Counter& notification = metrics::counter("n3_rx_signalling", "extension_notification");
  metrics::Counter& unexpected = metrics::counter("n3_rx_signalling", "unexpected");

  // n3_tx_dropped{...}
  metrics::Counter& no_tunnel = metrics::counter("n3_tx_dropped", "no_tunnel");
  metrics::Counter& tx_error = metrics::counter("n3_tx_dropped", "socket");

  metrics::Counter& path_failure = metrics::counter("n3_path_failures");
};

// Lets one log line a second through. The time is that of tick(), so it counts from the first tick
// after the line.
class LogGate {
 public:
  GSTACK_RT bool pass() noexcept { return std::exchange(open_, false); }
  GSTACK_RT void tick(uint64_t now_us) noexcept {
    if (open_) {
      return;
    }
    if (!opens_us_) {
      opens_us_ = now_us + kSecondUs;
    } else if (now_us >= *opens_us_) {
      open_ = true;
      opens_us_.reset();
    }
  }

 private:
  bool open_ = true;
  std::optional<uint64_t> opens_us_;
};

class N3Port final : public IN3Port {
 public:
  N3Port(int fd, const N3Config& config, BufferPool& packets, BufferPool& large_packets,
         IN3Sink& sink, const N3Options& options)
      : fd_(fd),
        local_(config.local_address),
        packets_(packets),
        large_packets_(large_packets),
        sink_(sink),
        tunnels_(options.tunnels),
        paths_(options.tunnels, gtpu::kPort,
               {.interval_us = options.echo_interval_s * kSecondUs,
                .response_us = uint64_t{options.t3_response_ms} * 1000,
                .requests = options.n3_requests}),
        spare_(kBatch * kMaxDatagramBytes) {}
  N3Port(const N3Port&) = delete;
  N3Port& operator=(const N3Port&) = delete;
  ~N3Port() override { ::close(fd_); }

  bool add_tunnel(UeKey ue, PduSessionId session, const GtpTunnel& ul,
                  uint32_t dl_teid) noexcept override {
    GSTACK_ASSERT(dl_teid != 0 && "TEID 0 is nobody's (TS 29.281 5.1)");
    if (tunnels_.full() || ul.peer.len != local_.len) {
      return false;
    }
    tunnels_.add({.ue = ue,
                  .session = session,
                  .error_reported = false,
                  .path = paths_.acquire(ul.peer),
                  .dl_teid = dl_teid,
                  .ul = ul});
    return true;
  }

  void remove_tunnel(UeKey ue, PduSessionId session) noexcept override {
    if (const Tunnel* const tunnel = tunnels_.find(ue, session)) {
      paths_.release(tunnel->path);
      tunnels_.remove(*tunnel);
    }
  }

  size_t receive(std::span<GtpRxItem> out) noexcept override {
    const size_t wanted = std::min(out.size(), kBatch);
    for (size_t i = 0; i < wanted; ++i) {
      prepare(i);
    }
    const int received =
        ::recvmmsg(fd_, rx_messages_.data(), static_cast<unsigned>(wanted), MSG_DONTWAIT, nullptr);
    if (received < 0) {
      if (errno != EAGAIN && errno != EINTR) {
        counters_.rx_error.add();
      }
      return 0;
    }
    size_t items = 0;
    for (size_t i = 0; i < static_cast<size_t>(received); ++i) {
      if (on_datagram(i, out[items])) {
        ++items;
      }
    }
    flush();
    return items;
  }

  void send(std::span<const GtpTxItem> items) noexcept override {
    for (const GtpTxItem& item : items) {
      const Tunnel* const tunnel = tunnels_.find(item.ue, item.session);
      if (tunnel == nullptr) {
        counters_.no_tunnel.add();
        continue;
      }
      const std::span<uint8_t> sdu = item.sdu.bytes();
      TxSlot& slot = next_tx();
      gtpu::write_g_pdu_header(std::span(slot.octets).first<gtpu::kGPduHeaderBytes>(),
                               tunnel->ul.teid, gtpu::PduType::ul, item.qfi, sdu.size());
      slot.parts = {{{slot.octets.data(), gtpu::kGPduHeaderBytes}, {sdu.data(), sdu.size()}}};
      complete(paths_.address(tunnel->path), 2);
    }
    flush();
  }

  void tick(uint64_t now_us) noexcept override {
    for (size_t path = 0; path < paths_.size(); ++path) {
      switch (paths_.tick(path, now_us)) {
        case PathTable::Due::nothing:
          break;
        case PathTable::Due::echo_request:
          answer(paths_.address(path), gtpu::make_echo_request(paths_.sequence(path)));
          break;
        case PathTable::Due::failure:
          counters_.path_failure.add();
          sink_.on_path_failure(paths_.address(path).ip());
          break;
      }
    }
    flush();
    extension_log_.tick(now_us);
    notification_log_.tick(now_us);
    if (now_us >= next_drop_check_us_) {
      next_drop_check_us_ = now_us + kSecondUs;
      count_kernel_drops();
    }
  }

  int fd() const noexcept override { return fd_; }

 private:
  // A datagram goes into the block, and what does not fit there into the spare memory of the slot.
  struct RxSlot {
    BufferPtr block;
    SocketAddress from;
    std::array<iovec, 2> parts{};
  };
  struct TxSlot {
    std::array<uint8_t, 36> octets{};  // the header of a G-PDU or a whole signalling message
    SocketAddress to;
    std::array<iovec, 2> parts{};
  };

  uint8_t* spare_of(size_t i) noexcept { return &spare_[i * kMaxDatagramBytes]; }

  void prepare(size_t i) noexcept {
    RxSlot& slot = rx_[i];
    if (!slot.block) {
      slot.block = packets_.try_acquire();
    }
    // Without a block the datagram is still read: signalling needs none, and what stays in the
    // socket would keep epoll from sleeping.
    size_t room = 0;
    if (slot.block) {
      const std::span<uint8_t> block = slot.block.bytes();
      GSTACK_ASSERT(block.size() > kDatagramOffset + kMacBytes && "the blocks are too small");
      room = std::min(block.size() - kDatagramOffset - kMacBytes, kMaxDatagramBytes);
      slot.parts[0] = {&block[kDatagramOffset], room};
    }
    slot.parts[1] = {spare_of(i) + room, kMaxDatagramBytes - room};

    msghdr& header = rx_messages_[i].msg_hdr;
    header.msg_name = slot.from.data();
    header.msg_namelen = SocketAddress::kMaxBytes;
    header.msg_iov = slot.block ? slot.parts.data() : &slot.parts[1];
    header.msg_iovlen = slot.block ? 2 : 1;
  }

  // true: out is an SDU for ran-up.
  bool on_datagram(size_t i, GtpRxItem& out) noexcept {
    RxSlot& slot = rx_[i];
    const size_t size = rx_messages_[i].msg_len;
    if ((rx_messages_[i].msg_hdr.msg_flags & MSG_TRUNC) != 0) {
      counters_.too_long.add();
      return false;
    }
    const bool in_block = slot.block && size <= slot.parts[0].iov_len;
    std::span<const uint8_t> datagram(spare_of(i), size);
    if (in_block) {
      datagram = slot.block.bytes().subspan(kDatagramOffset, size);
    } else if (slot.block) {  // in two parts
      std::memcpy(spare_of(i), slot.parts[0].iov_base, slot.parts[0].iov_len);
    }

    const auto parsed = gtpu::parse(datagram);
    if (!parsed) {
      const bool malformed = parsed.error().code == Errc::parse_error;
      (malformed ? counters_.malformed : counters_.unsupported).add();
      return false;
    }
    const gtpu::Message& message = parsed.value();
    if (message.type == gtpu::MessageType::g_pdu && message.unsupported_extension == 0) {
      return on_g_pdu(slot, in_block, datagram, message, out);
    }
    on_signalling(slot.from, message, datagram);
    return false;
  }

  bool on_g_pdu(RxSlot& slot, bool in_block, std::span<const uint8_t> datagram,
                const gtpu::Message& message, GtpRxItem& out) noexcept {
    const TunnelTable::DlMatch match = tunnels_.find_dl(message.teid);
    if (match.tunnel == nullptr) {
      (match.old_generation ? counters_.old_teid : counters_.unknown_teid).add();
      if (message.teid != 0) {  // 7.3.1
        answer(slot.from.with_port(gtpu::kPort),
               gtpu::make_error_indication(message.teid, n3::octets(local_)));
      }
      return false;
    }
    if (!message.session || message.session->type != gtpu::PduType::dl) {
      counters_.no_qfi.add();
      return false;
    }
    const std::span<const uint8_t> sdu = datagram.subspan(message.header_bytes);
    if (sdu.empty()) {  // sent to measure the delay (5.2.2.7)
      counters_.no_data.add();
      return false;
    }
    if (in_block) {
      slot.block.set_window(static_cast<uint32_t>(kDatagramOffset) + message.header_bytes,
                            static_cast<uint32_t>(sdu.size()));
      out.sdu = std::move(slot.block);
    } else if (!slot.block || !copy_to_large(sdu, out.sdu)) {
      counters_.no_buffer.add();
      return false;
    }
    out.ue = match.tunnel->ue;
    out.session = match.tunnel->session;
    out.qfi = message.session->qfi;
    return true;
  }

  bool copy_to_large(std::span<const uint8_t> sdu, BufferPtr& out) noexcept {
    BufferPtr large = large_packets_.try_acquire();
    if (!large) {
      return false;
    }
    GSTACK_ASSERT(large.bytes().size() >= kSduOffset + kMaxSduBytes + kMacBytes &&
                  "the large blocks are too small");
    large.set_window(kSduOffset, static_cast<uint32_t>(sdu.size()));
    std::memcpy(large.bytes().data(), sdu.data(), sdu.size());
    out = std::move(large);
    return true;
  }

  // Everything but a G-PDU that can be read.
  void on_signalling(const SocketAddress& from, const gtpu::Message& message,
                     std::span<const uint8_t> datagram) noexcept {
    if (message.unsupported_extension != 0) {  // 7.2.3
      counters_.extension.add();
      if (extension_log_.pass()) {
        GSTACK_LOG(gnb, warn, "n3: message type={} with the unknown extension header {:#04x}",
                   message.type, message.unsupported_extension);
      }
      answer(from.with_port(gtpu::kPort), gtpu::make_supported_extension_headers_notification());
      return;
    }
    switch (message.type) {
      case gtpu::MessageType::echo_request:
        counters_.echo_request.add();
        answer(from, gtpu::make_echo_response(message.sequence.value_or(0)));  // 4.4.2.2
        break;
      case gtpu::MessageType::echo_response:
        if (message.sequence && paths_.on_echo_response(from.ip(), *message.sequence)) {
          counters_.echo_response.add();
        } else {
          counters_.unexpected.add();
        }
        break;
      case gtpu::MessageType::error_indication:
        on_error_indication(datagram.subspan(message.header_bytes));
        break;
      case gtpu::MessageType::supported_extension_headers_notification:
        counters_.notification.add();
        if (notification_log_.pass()) {  // the only one that the gNB sends (5.2.2.7)
          GSTACK_LOG(gnb, error, "n3: the UPF does not know the PDU Session Container");
        }
        break;
      case gtpu::MessageType::end_marker:
        counters_.end_marker.add();
        break;
      default:
        counters_.unexpected.add();
        break;
    }
  }

  void on_error_indication(std::span<const uint8_t> elements) noexcept {
    const auto indication = gtpu::parse_error_indication(elements);
    if (!indication) {
      counters_.malformed.add();
      return;
    }
    counters_.error_indication.add();
    const std::span<const uint8_t> address = indication.value().peer;
    IpAddress upf{.bytes = {}, .len = static_cast<uint8_t>(address.size())};
    std::copy(address.begin(), address.end(), upf.bytes.begin());
    Tunnel* const tunnel = tunnels_.find_ul(upf, indication.value().teid);
    // One for every UL packet until ran-cp has released the session; up_evt must not fill up.
    if (tunnel != nullptr && !std::exchange(tunnel->error_reported, true)) {
      sink_.on_error_indication(tunnel->ue, tunnel->session);
    }
  }

  // --- To the socket --------------------------------------------------------------------------

  TxSlot& next_tx() noexcept {
    if (tx_count_ == kBatch) {
      flush();
    }
    return tx_[tx_count_];
  }
  // The slot of next_tx() is filled. flush() reads the address and the parts.
  void complete(SocketAddress& to, size_t parts) noexcept {
    msghdr& header = tx_messages_[tx_count_].msg_hdr;
    header.msg_name = to.data();
    header.msg_namelen = to.size();
    header.msg_iov = tx_[tx_count_].parts.data();
    header.msg_iovlen = parts;
    ++tx_count_;
  }
  void answer(const SocketAddress& to, std::span<const uint8_t> message) noexcept {
    TxSlot& slot = next_tx();
    GSTACK_ASSERT(message.size() <= slot.octets.size());
    std::copy(message.begin(), message.end(), slot.octets.begin());
    slot.to = to;
    slot.parts[0] = {slot.octets.data(), message.size()};
    complete(slot.to, 1);
  }
  void flush() noexcept {
    size_t done = 0;
    while (done < tx_count_) {
      const int sent = ::sendmmsg(fd_, &tx_messages_[done], static_cast<unsigned>(tx_count_ - done),
                                  MSG_DONTWAIT);
      if (sent > 0) {
        done += static_cast<size_t>(sent);
      } else {  // about the first one only: no route, or no room in the socket
        counters_.tx_error.add();
        ++done;
      }
    }
    tx_count_ = 0;
  }

  void count_kernel_drops() noexcept {
    std::array<uint32_t, SK_MEMINFO_VARS> info{};
    socklen_t size = sizeof(info);
    if (::getsockopt(fd_, SOL_SOCKET, SO_MEMINFO, info.data(), &size) == 0 &&
        size == sizeof(info)) {
      const uint32_t drops = info[SK_MEMINFO_DROPS];
      counters_.socket_full.add(drops - kernel_drops_);  // may have wrapped
      kernel_drops_ = drops;
    }
  }

  int fd_;
  IpAddress local_;
  BufferPool& packets_;
  BufferPool& large_packets_;
  IN3Sink& sink_;
  TunnelTable tunnels_;
  PathTable paths_;
  Counters counters_;

  std::array<RxSlot, kBatch> rx_{};
  std::array<mmsghdr, kBatch> rx_messages_{};
  std::vector<uint8_t> spare_;

  std::array<TxSlot, kBatch> tx_{};
  std::array<mmsghdr, kBatch> tx_messages_{};
  size_t tx_count_ = 0;

  LogGate extension_log_, notification_log_;
  uint64_t next_drop_check_us_ = 0;
  uint32_t kernel_drops_ = 0;
};

Error system_error(std::string what, int error) {
  const bool exhausted = error == EMFILE || error == ENFILE || error == ENOBUFS || error == ENOMEM;
  return Error{exhausted ? Errc::no_resource : Errc::io_error,
               "N3: " + std::move(what) + ": " + std::generic_category().message(error)};
}

// A bound socket. No SO_REUSEADDR or SO_REUSEPORT: they would hide that the port is taken (7.3).
Result<int> open_socket(const IpAddress& address, int receive_buffer_bytes) {
  SocketAddress local(address, gtpu::kPort);
  const int fd = ::socket(local.family(), SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return system_error("socket", errno);
  }
  const int on = 1;
  // Otherwise ::ffff:a.b.c.d would open an IPv4 port with addresses in another form.
  if ((local.family() == AF_INET6 &&
       ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on)) != 0) ||
      ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &receive_buffer_bytes,
                   sizeof(receive_buffer_bytes)) != 0 ||
      ::bind(fd, local.data(), local.size()) != 0) {
    const int error = errno;
    ::close(fd);
    return system_error("bind to " + local.text() + " port " + std::to_string(gtpu::kPort), error);
  }
  int granted = 0;
  socklen_t size = sizeof(granted);
  if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &granted, &size) == 0) {
    granted /= 2;  // the kernel doubles it for its own overhead (socket(7))
    if (granted < receive_buffer_bytes) {
      GSTACK_LOG(gnb, warn, "n3: receive buffer of {} bytes instead of {}, see net.core.rmem_max",
                 granted, receive_buffer_bytes);
    }
  }
  return fd;
}

}  // namespace

Result<std::unique_ptr<IN3Port>> make_n3_port(const N3Config& config, BufferPool& packets,
                                              BufferPool& large_packets, IN3Sink& sink,
                                              const N3Options& options) {
  const auto invalid = [](const char* what) {
    return Error{Errc::invalid_argument, std::string("N3: ") + what};
  };
  if (config.local_address.len != 4 && config.local_address.len != 16) {
    return invalid("the local address is missing");
  }
  const std::span<const uint8_t> octets = n3::octets(config.local_address);
  if (std::all_of(octets.begin(), octets.end(), [](uint8_t octet) { return octet == 0; })) {
    return invalid("the local address must be one address of this machine, not all of them");
  }
  if (options.echo_interval_s < 60) {
    return invalid("Echo Requests must be 60 s apart or more (TS 29.281 7.2.1)");
  }
  if (options.t3_response_ms == 0 || options.n3_requests == 0) {
    return invalid("T3-RESPONSE and N3-REQUESTS must not be 0");
  }
  if (options.receive_buffer_bytes <= 0) {
    return invalid("the receive buffer must not be empty");
  }
  const Result<int> fd = open_socket(config.local_address, options.receive_buffer_bytes);
  if (!fd) {
    return fd.error();
  }
  return std::unique_ptr<IN3Port>(
      std::make_unique<N3Port>(fd.value(), config, packets, large_packets, sink, options));
}

}  // namespace gstack::ran
