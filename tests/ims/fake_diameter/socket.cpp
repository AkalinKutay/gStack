#include "tests/ims/fake_diameter/socket.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <algorithm>
#include <cerrno>
#include <system_error>

namespace gstack::fake_diameter {
namespace {

Result<sockaddr_in> tcp_address(const std::string& address, uint16_t port) {
  sockaddr_in name{};
  name.sin_family = AF_INET;
  name.sin_port = htons(port);
  if (inet_pton(AF_INET, address.c_str(), &name.sin_addr) != 1) {
    return Error{Errc::invalid_argument, "not an IPv4 address: " + address};
  }
  return name;
}

template <class Name>
const sockaddr* generic(const Name& name) {
  return reinterpret_cast<const sockaddr*>(&name);
}

Result<Fd> tcp_socket() {
  Fd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  if (!fd.valid()) return errno_error("socket");
  const int on = 1;
  if (::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0 ||
      ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) != 0) {
    return errno_error("setsockopt");
  }
  return fd;
}

}  // namespace

Error errno_error(const std::string& what) {
  return {Errc::io_error, what + ": " + std::generic_category().message(errno)};
}

Result<Fd> listen_tcp(const std::string& address, uint16_t port) {
  const Result<sockaddr_in> name = tcp_address(address, port);
  if (!name) return name.error();
  Result<Fd> fd = tcp_socket();
  if (!fd) return fd;
  if (::bind(fd.value().get(), generic(name.value()), sizeof(sockaddr_in)) != 0 ||
      ::listen(fd.value().get(), 8) != 0) {
    return errno_error("listen on " + address + ":" + std::to_string(port));
  }
  return fd;
}

Result<Fd> connect_tcp(const std::string& address, uint16_t port) {
  const Result<sockaddr_in> name = tcp_address(address, port);
  if (!name) return name.error();
  Result<Fd> fd = tcp_socket();
  if (!fd) return fd;
  if (::connect(fd.value().get(), generic(name.value()), sizeof(sockaddr_in)) != 0) {
    return errno_error("connect to " + address + ":" + std::to_string(port));
  }
  return fd;
}

Result<uint16_t> local_port(const Fd& socket) {
  sockaddr_in name{};
  socklen_t size = sizeof name;
  if (::getsockname(socket.get(), reinterpret_cast<sockaddr*>(&name), &size) != 0) {
    return errno_error("getsockname");
  }
  return ntohs(name.sin_port);
}

Result<Fd> listen_unix(const std::string& path) {
  sockaddr_un name{};
  name.sun_family = AF_UNIX;
  if (path.size() >= sizeof name.sun_path) {
    return Error{Errc::invalid_argument, "socket path is too long: " + path};
  }
  std::ranges::copy(path, name.sun_path);
  struct stat status {};
  if (::lstat(path.c_str(), &status) == 0 && S_ISSOCK(status.st_mode)) ::unlink(path.c_str());
  Fd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  if (!fd.valid()) return errno_error("socket");
  if (::bind(fd.get(), generic(name), sizeof name) != 0 || ::listen(fd.get(), 8) != 0) {
    return errno_error("listen on " + path);
  }
  return fd;
}

}  // namespace gstack::fake_diameter
