#include "tests/ims/client/sockets.h"

#include <arpa/inet.h>
#include <fmt/format.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <memory>

namespace gstack::ims_client {

FileDescriptor::~FileDescriptor() {
  if (fd_ >= 0) close(fd_);
}

sockaddr_in socket_address(const std::string& address, uint16_t port) noexcept {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  out.sin_addr.s_addr = inet_addr(address.c_str());
  return out;
}

Error socket_error(const char* what, int code) {
  return Error{code == EPERM ? Errc::permission_denied : Errc::io_error,
               fmt::format("{}: {}", what, std::generic_category().message(code))};
}

Result<FileDescriptor> bound_socket(int type, const LocalAddress& local, uint16_t port) {
  FileDescriptor fd(socket(AF_INET, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (fd.get() < 0) return socket_error("socket", errno);
  if (type == SOCK_STREAM) {
    // Listener and outgoing connections use the same port (TS 33.203 V17.1.0, 7.1).
    const int on = 1;
    if (setsockopt(fd.get(), SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on)) != 0) {
      return socket_error("SO_REUSEPORT", errno);
    }
  }
  if (!local.interface.empty() &&
      setsockopt(fd.get(), SOL_SOCKET, SO_BINDTODEVICE, local.interface.c_str(),
                 static_cast<socklen_t>(local.interface.size())) != 0) {
    return socket_error("SO_BINDTODEVICE", errno);
  }
  const sockaddr_in address = socket_address(local.address, port);
  if (bind(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
    return Error{Errc::io_error, fmt::format("bind {}:{}: {}", local.address, port,
                                             std::generic_category().message(errno))};
  }
  return fd;
}

Result<std::string> interface_address(const std::string& interface) {
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return socket_error("getifaddrs", errno);
  const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owner(list, &freeifaddrs);
  for (const ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next) {
    if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_INET ||
        interface != entry->ifa_name) {
      continue;
    }
    sockaddr_in address{};
    std::memcpy(&address, entry->ifa_addr, sizeof(address));
    std::array<char, INET_ADDRSTRLEN> text{};
    inet_ntop(AF_INET, &address.sin_addr, text.data(), text.size());
    return std::string(text.data());
  }
  return Error{Errc::not_found, "no IPv4 address on interface " + interface};
}

}  // namespace gstack::ims_client
