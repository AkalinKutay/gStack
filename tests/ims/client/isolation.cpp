#include "tests/ims/client/isolation.h"

#include <fcntl.h>
#include <linux/nsfs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include <fstream>
#include <string>

#include "tests/ims/client/sockets.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

std::optional<uint64_t> namespace_number(const char* path) {
  struct stat status {};
  if (stat(path, &status) != 0) return std::nullopt;
  return status.st_ino;
}

// The initial user namespace maps every id to itself (user_namespaces(7)).
bool in_child_user_namespace() {
  std::ifstream map("/proc/thread-self/uid_map");
  std::string first;
  std::string rest;
  std::getline(map, first);
  std::getline(map, rest);
  const std::vector<std::string_view> words = split(first, ' ');
  const bool everything = words.size() == 3 && words[0] == "0" && words[1] == "0" &&
                          words[2] == "4294967295" && rest.empty();
  return !words.empty() && !everything;
}

bool owned_by_our_user_namespace() {
  const FileDescriptor network(open("/proc/thread-self/ns/net", O_RDONLY | O_CLOEXEC));
  if (network.get() < 0) return false;
  const FileDescriptor owner(ioctl(network.get(), NS_GET_USERNS));
  struct stat status {};
  if (owner.get() < 0 || fstat(owner.get(), &status) != 0) return false;
  return namespace_number("/proc/thread-self/ns/user") == status.st_ino;
}

}  // namespace

NetworkNamespace read_network_namespace() {
  return {.own = namespace_number("/proc/thread-self/ns/net"),
          .machine = namespace_number("/proc/1/ns/net"),
          .in_child_user_namespace = in_child_user_namespace(),
          .owned_by_our_user_namespace = owned_by_our_user_namespace()};
}

Result<void> require_isolation(const NetworkNamespace& network) {
  // Without the right to look at process 1, a namespace that our own user namespace made cannot be
  // the machine's.
  const bool separate =
      network.machine ? network.own && *network.own != *network.machine
                      : network.in_child_user_namespace && network.owned_by_our_user_namespace;
  if (separate) return {};
  return Error{Errc::permission_denied,
               "IPsec needs a network namespace of its own, not the machine's: "
               "use 'unshare -Urn' or 'ip netns exec'"};
}

}  // namespace gstack::ims_client
