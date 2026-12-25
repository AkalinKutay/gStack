#include "common/sctp/sctp.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <system_error>
#include <utility>
#include <vector>

#include "common/types.h"

namespace gstack {
namespace {

// Room that every read leaves for a notification. Only a lost association can have a longer one,
// with the reason of the peer, which nobody needs.
constexpr size_t kNotificationBytes = std::max(sizeof(sctp_assoc_change), sizeof(sctp_pdapi_event));
constexpr size_t kInitialBufferBytes = size_t{16} * 1024;
// Reads per on_readable(), so that one busy peer does not hold up the rest of the event loop.
constexpr int kReadsPerCall = 64;

Error system_error(std::string what, int error) {
  Errc code = Errc::io_error;
  if (error == EMFILE || error == ENFILE || error == ENOBUFS || error == ENOMEM) {
    code = Errc::no_resource;
  }
  return Error{code, "SCTP: " + std::move(what) + ": " + std::generic_category().message(error)};
}

class Descriptor {
 public:
  explicit Descriptor(int fd) noexcept : fd_(fd) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  ~Descriptor() { reset(); }

  int get() const noexcept { return fd_; }
  int release() noexcept { return std::exchange(fd_, -1); }
  void reset() noexcept {
    if (fd_ >= 0) {
      ::close(release());
    }
  }

 private:
  int fd_;
};

class Transport final : public ISctpTransport {
 public:
  explicit Transport(int fd) : fd_(fd), buffer_(kInitialBufferBytes) {}
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;
  ~Transport() override {
    GSTACK_ASSERT(!in_callback_ && "a handler destroys the transport only in on_closed()");
    Transport::close();
  }

  void set_handler(ISctpHandler* handler) override { handler_ = handler; }

  bool send(uint16_t stream, uint32_t ppid, std::span<const uint8_t> message) override {
    if (stream >= streams_) {
      return false;
    }
    sctp_sndrcvinfo info{};
    info.sinfo_stream = stream;
    info.sinfo_ppid = htonl(ppid);
    // The peer may be gone already while its notification still waits: no SIGPIPE.
    return sctp_send(fd_.get(), message.data(), message.size(), &info, MSG_NOSIGNAL) >= 0;
  }

  // The kernel sends what is queued and then shuts the association down. Unread messages would make
  // it abort at once, so they are thrown away first; SHUT_RD keeps new ones out.
  void close() override {
    if (streams_ != 0) {
      ::shutdown(fd_.get(), SHUT_RD);
      std::array<uint8_t, 4096>
          unread{};  // not buffer_: the handler may be reading a message in it
      while (::recv(fd_.get(), unread.data(), unread.size(), 0) > 0) {
      }
      ::explicit_bzero(unread.data(), unread.size());
    }
    if (!in_callback_) {
      forget_message();
    }
    release();
  }

  int fd() const noexcept override { return fd_.get(); }

  void on_readable() override {
    GSTACK_ASSERT(handler_ != nullptr && !in_callback_);
    for (int i = 0; i < kReadsPerCall && fd_.get() >= 0; ++i) {
      if (!read()) {
        return;  // *this may be gone
      }
    }
  }

 private:
  // false: nothing left to read, or on_closed() was called.
  bool read() {
    if (buffer_.size() - used_ < kNotificationBytes) {
      grow();
    }
    sctp_sndrcvinfo info{};
    int flags = 0;
    const ssize_t received = sctp_recvmsg(fd_.get(), &buffer_[used_], buffer_.size() - used_,
                                          nullptr, nullptr, &info, &flags);
    if (received < 0) {
      if (errno == EINTR) {
        return true;
      }
      return errno == EAGAIN ? false : lose();
    }
    if (received == 0) {  // the peer shuts the association down; its last message was read before
      return lose();
    }
    if ((flags & MSG_NOTIFICATION) != 0) {
      return on_notification({&buffer_[used_], static_cast<size_t>(received)});
    }
    used_ += static_cast<size_t>(received);
    if (used_ > kSctpMaxMessageBytes) {
      return lose();
    }
    if ((flags & MSG_EOR) != 0) {
      in_callback_ = true;
      handler_->on_message(info.sinfo_stream, ntohl(info.sinfo_ppid), {buffer_.data(), used_});
      in_callback_ = false;
      forget_message();
    }
    return true;
  }

  // Messages carry keys (K_gNB in NGAP). The buffer lives as long as the association, so what is in
  // it must not stay there.
  void forget_message() noexcept { ::explicit_bzero(buffer_.data(), std::exchange(used_, 0)); }

  void grow() {
    std::vector<uint8_t> larger(2 * buffer_.size());
    std::copy_n(buffer_.begin(), used_, larger.begin());
    ::explicit_bzero(buffer_.data(), used_);
    buffer_.swap(larger);
  }

  bool on_notification(std::span<const uint8_t> notification) {
    uint16_t type = 0;
    if (!copy(notification, type)) {
      return true;
    }
    switch (type) {
      case SCTP_ASSOC_CHANGE: {
        sctp_assoc_change change{};
        if (!copy(notification, change)) {
          return true;
        }
        if (change.sac_state != SCTP_COMM_UP && change.sac_state != SCTP_RESTART) {
          return lose();
        }
        forget_message();  // a restart ends the one that was being received
        streams_ = std::min(change.sac_inbound_streams, change.sac_outbound_streams);
        in_callback_ = true;
        handler_->on_connected(streams_);
        in_callback_ = false;
        return true;
      }
      case SCTP_PARTIAL_DELIVERY_EVENT:  // the rest of the current message will not come
        forget_message();
        return true;
      default:
        return true;
    }
  }

  template <class T>
  static bool copy(std::span<const uint8_t> from, T& to) noexcept {
    if (from.size() < sizeof(T)) {
      return false;
    }
    std::memcpy(&to, from.data(), sizeof(T));
    return true;
  }

  void release() noexcept {
    fd_.reset();
    streams_ = 0;
  }

  bool lose() {
    forget_message();
    release();
    handler_->on_closed();
    return false;
  }

  Descriptor fd_;
  ISctpHandler* handler_ = nullptr;
  uint16_t streams_ = 0;  // 0: no association
  std::vector<uint8_t> buffer_;
  size_t used_ = 0;           // of the message that is being received
  bool in_callback_ = false;  // on_connected() or on_message()
};

Result<sockaddr_in> parse_address(const std::string& address, uint16_t port) {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  if (inet_pton(AF_INET, address.c_str(), &out.sin_addr) != 1) {
    return Error{Errc::invalid_argument, "SCTP: '" + address + "' is not an IPv4 address"};
  }
  return out;
}

const sockaddr* generic(const sockaddr_in& address) noexcept {
  return reinterpret_cast<const sockaddr*>(&address);
}

// A non-blocking socket with the options that every association made with it inherits.
Result<int> open_socket(uint16_t streams) {
  if (streams == 0) {
    return Error{Errc::invalid_argument, "SCTP: at least one stream is needed"};
  }
  Descriptor fd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_SCTP));
  if (fd.get() < 0) {
    return system_error("socket", errno);
  }
  sctp_initmsg init{};
  init.sinit_num_ostreams = streams;
  init.sinit_max_instreams = streams;
  init.sinit_max_attempts = 2;  // repetitions: a silent peer is given up after 1 + 2 + 4 s
  // The kernel's defaults take minutes to notice a peer that vanished without a word; these values
  // take about 30 s on an idle association and 11 s when something was sent (ran-protocols.md 7.1).
  sctp_rtoinfo timeout{};
  timeout.srto_initial = 1000;
  timeout.srto_min = 1000;
  timeout.srto_max = 5000;
  sctp_paddrparams path{};
  path.spp_flags = SPP_HB_ENABLE;
  path.spp_hbinterval = 5000;
  path.spp_pathmaxrxt = 4;
  sctp_assocparams association{};
  association.sasoc_asocmaxrxt = 4;
  sctp_event_subscribe events{};
  events.sctp_data_io_event = 1;
  events.sctp_association_event = 1;
  events.sctp_partial_delivery_event = 1;
  const int on = 1;
  // The kernel refuses a message longer than the send buffer and has to deliver one longer than the
  // receive buffer in pieces; it doubles both values.
  const int buffer_bytes = kSctpMaxMessageBytes;
  if (setsockopt(fd.get(), SOL_SOCKET, SO_SNDBUF, &buffer_bytes, sizeof(buffer_bytes)) != 0 ||
      setsockopt(fd.get(), SOL_SOCKET, SO_RCVBUF, &buffer_bytes, sizeof(buffer_bytes)) != 0 ||
      setsockopt(fd.get(), IPPROTO_SCTP, SCTP_INITMSG, &init, sizeof(init)) != 0 ||
      setsockopt(fd.get(), IPPROTO_SCTP, SCTP_RTOINFO, &timeout, sizeof(timeout)) != 0 ||
      setsockopt(fd.get(), IPPROTO_SCTP, SCTP_PEER_ADDR_PARAMS, &path, sizeof(path)) != 0 ||
      setsockopt(fd.get(), IPPROTO_SCTP, SCTP_ASSOCINFO, &association, sizeof(association)) != 0 ||
      setsockopt(fd.get(), IPPROTO_SCTP, SCTP_EVENTS, &events, sizeof(events)) != 0 ||
      setsockopt(fd.get(), IPPROTO_SCTP, SCTP_NODELAY, &on, sizeof(on)) != 0) {
    return system_error("setsockopt", errno);
  }
  return fd.release();
}

}  // namespace

Result<std::unique_ptr<ISctpTransport>> sctp_connect(const std::string& local_address,
                                                     const std::string& address, uint16_t port,
                                                     uint16_t streams) {
  const Result<sockaddr_in> peer = parse_address(address, port);
  if (!peer) {
    return peer.error();
  }
  const Result<sockaddr_in> local = parse_address(local_address, 0);
  if (!local) {
    return local.error();
  }
  if (local.value().sin_addr.s_addr == htonl(INADDR_ANY)) {
    return Error{Errc::invalid_argument, "SCTP: the local address must be one address"};
  }
  const Result<int> opened = open_socket(streams);
  if (!opened) {
    return opened.error();
  }
  Descriptor fd(opened.value());
  if (::bind(fd.get(), generic(local.value()), sizeof(sockaddr_in)) != 0) {
    return system_error("bind to " + local_address, errno);
  }
  if (::connect(fd.get(), generic(peer.value()), sizeof(sockaddr_in)) != 0 &&
      errno != EINPROGRESS) {
    return system_error("connect to " + address, errno);
  }
  return std::unique_ptr<ISctpTransport>(std::make_unique<Transport>(fd.release()));
}

Result<std::unique_ptr<SctpListener>> SctpListener::create(const std::string& address,
                                                           uint16_t port, uint16_t streams) {
  const Result<sockaddr_in> local = parse_address(address, port);
  if (!local) {
    return local.error();
  }
  const Result<int> opened = open_socket(streams);
  if (!opened) {
    return opened.error();
  }
  Descriptor fd(opened.value());
  // An association that an earlier process left behind keeps the port while it waits for a dead
  // peer. A second listener is still refused.
  const int on = 1;
  if (setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0) {
    return system_error("setsockopt", errno);
  }
  const std::string name = address + ":" + std::to_string(port);
  if (::bind(fd.get(), generic(local.value()), sizeof(sockaddr_in)) != 0) {
    return system_error("bind to " + name, errno);
  }
  if (::listen(fd.get(), SOMAXCONN) != 0) {
    return system_error("listen on " + name, errno);
  }
  return std::unique_ptr<SctpListener>(new SctpListener(fd.release()));
}

SctpListener::~SctpListener() { ::close(fd_); }

Result<std::unique_ptr<ISctpTransport>> SctpListener::accept() {
  const int fd = ::accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
  if (fd < 0) {
    // The association may have ended again before it was accepted.
    if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED || errno == EPROTO) {
      return std::unique_ptr<ISctpTransport>();
    }
    return system_error("accept", errno);
  }
  return std::unique_ptr<ISctpTransport>(std::make_unique<Transport>(fd));
}

}  // namespace gstack
