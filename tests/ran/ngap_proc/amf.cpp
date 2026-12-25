#include "tests/ran/ngap_proc/amf.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <system_error>
#include <utility>

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

void check(bool good, const char* what) {
  if (!good) throw std::system_error(errno, std::generic_category(), what);
}

sockaddr_in address_of(const char* address, uint16_t port) {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  check(inet_pton(AF_INET, address, &out.sin_addr) == 1, "inet_pton");
  return out;
}

int open_socket(uint16_t streams) {
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
  check(fd >= 0, "socket");
  sctp_initmsg init{};
  init.sinit_num_ostreams = streams;
  init.sinit_max_instreams = streams;
  sctp_event_subscribe events{};
  events.sctp_data_io_event = 1;
  const int on = 1;
  const sockaddr_in local = address_of(kAmfAddress, kPort);
  check(setsockopt(fd, IPPROTO_SCTP, SCTP_INITMSG, &init, sizeof(init)) == 0 &&
            setsockopt(fd, IPPROTO_SCTP, SCTP_EVENTS, &events, sizeof(events)) == 0 &&
            // Without it a message waits for the acknowledgement of the one before, up to 200 ms.
            setsockopt(fd, IPPROTO_SCTP, SCTP_NODELAY, &on, sizeof(on)) == 0 &&
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) == 0 &&
            ::bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0,
        "options and bind");
  return fd;
}

}  // namespace

void set_loopback(bool up) {
  const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  check(fd >= 0, "socket");
  ifreq request{};
  std::strcpy(request.ifr_name, "lo");
  check(ioctl(fd, SIOCGIFFLAGS, &request) == 0, "SIOCGIFFLAGS");
  const int flags = up ? request.ifr_flags | IFF_UP : request.ifr_flags & ~IFF_UP;
  request.ifr_flags = static_cast<decltype(request.ifr_flags)>(flags);
  check(ioctl(fd, SIOCSIFFLAGS, &request) == 0, "SIOCSIFFLAGS");
  ::close(fd);
}

Amf::~Amf() {
  stop_listening();
  if (fd_ >= 0) abort();
}

void Amf::listen(uint16_t streams) {
  listener_ = open_socket(streams);
  check(::listen(listener_, 4) == 0, "listen");
  check(fcntl(listener_, F_SETFL, O_NONBLOCK) == 0, "fcntl");
}

void Amf::stop_listening() {
  if (listener_ >= 0) ::close(std::exchange(listener_, -1));
}

void Amf::poll() {
  if (fd_ < 0 && listener_ >= 0) {
    sockaddr_in gnb{};
    socklen_t size = sizeof(gnb);
    fd_ = accept4(listener_, reinterpret_cast<sockaddr*>(&gnb), &size, SOCK_CLOEXEC);
    if (fd_ >= 0) {
      ++accepted;
      gnb_port_ = ntohs(gnb.sin_port);
    }
  }
  while (fd_ >= 0 && reading_) {
    Octets octets(300'000);
    sctp_sndrcvinfo info{};
    int flags = MSG_DONTWAIT;
    const ssize_t size =
        sctp_recvmsg(fd_, octets.data(), octets.size(), nullptr, nullptr, &info, &flags);
    if (size < 0 && errno == EAGAIN) return;
    if (size <= 0) {
      ::close(std::exchange(fd_, -1));
      return;
    }
    octets.resize(static_cast<size_t>(size));
    received.push_back({info.sinfo_stream, ntohl(info.sinfo_ppid), std::move(octets)});
  }
}

void Amf::send(uint16_t stream, uint32_t ppid, const Octets& octets) {
  check(sctp_sendmsg(fd_, octets.data(), octets.size(), nullptr, 0, htonl(ppid), 0, stream, 0, 0) >=
            0,
        "sctp_sendmsg");
}

void Amf::shut_down() { ::close(std::exchange(fd_, -1)); }

void Amf::abort() {
  const linger now{.l_onoff = 1, .l_linger = 0};
  setsockopt(fd_, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
  ::close(std::exchange(fd_, -1));
}

void Amf::restart() {
  stop_listening();
  set_loopback(false);
  abort();
  set_loopback(true);
  fd_ = open_socket(33);
  const sockaddr_in gnb = address_of(kGnbAddress, gnb_port_);
  check(::connect(fd_, reinterpret_cast<const sockaddr*>(&gnb), sizeof(gnb)) == 0, "connect");
}

}  // namespace gstack::ran::ngap::test
