#include "core/udm/store/key_file.h"

#include <fcntl.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <system_error>

namespace gstack::core::store {
namespace {

class Descriptor {
 public:
  explicit Descriptor(int fd) noexcept : fd_(fd) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  ~Descriptor() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  int get() const noexcept { return fd_; }

 private:
  int fd_;
};

Error failed(Errc code, const std::string& path, const std::string& reason) {
  return {code, "key file " + path + ": " + reason};
}
Error system_failed(const std::string& path) {
  const int code = errno;
  return failed(code == ENOENT ? Errc::not_found : Errc::io_error, path,
                std::generic_category().message(code));
}

}  // namespace

Result<Key256> read_key_file(const std::string& path) {
  // O_NONBLOCK: a FIFO must not stop the start. The checks use the open file, not the path, which
  // could name another file by then.
  const Descriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
  struct stat status {};
  if (file.get() < 0 || ::fstat(file.get(), &status) != 0) {
    return system_failed(path);
  }
  if (!S_ISREG(status.st_mode)) {
    return failed(Errc::invalid_argument, path, "not a regular file");
  }
  // An ACL that lets somebody else in shows up in the group bits (acl(5)).
  if ((status.st_mode & 07177) != 0) {
    return failed(Errc::permission_denied, path, "the mode must be 0600");
  }
  constexpr size_t kSize = Key256::size();
  crypto::SecretBytes<kSize + 1> octets;  // one more, to see that the file is longer
  size_t size = 0;
  while (size < octets.size()) {
    const ssize_t count = ::read(file.get(), octets.data() + size, octets.size() - size);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      return system_failed(path);
    }
    if (count == 0) {
      break;
    }
    size += static_cast<size_t>(count);
  }
  if (size != kSize) {
    return failed(Errc::invalid_argument, path, "must have exactly 32 octets");
  }
  return Key256(octets.bytes().first<kSize>());
}

namespace {

bool write_all(int fd, BytesView octets) {
  while (!octets.empty()) {
    const ssize_t count = ::write(fd, octets.data(), octets.size());
    if (count < 0 && errno != EINTR) {
      return false;
    }
    octets = octets.subspan(count < 0 ? 0 : static_cast<size_t>(count));
  }
  return true;
}

}  // namespace

Result<void> create_key_file(const std::string& path) {
  Key256 key;
  GSTACK_ASSERT(RAND_priv_bytes(key.data(), static_cast<int>(Key256::size())) == 1);
  const Descriptor file(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
  if (file.get() < 0) {
    return errno == EEXIST ? failed(Errc::invalid_state, path, "exists already")
                           : system_failed(path);
  }
  const std::string parent = std::filesystem::path(path).parent_path();
  const Descriptor directory(
      ::open(parent.empty() ? "." : parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  // fchmod: the umask can have taken away the rights of the owner. The directory entry must be on
  // disk as well, or a power cut takes the file away after the first keys were encrypted with it.
  if (::fchmod(file.get(), 0600) != 0 || !write_all(file.get(), key.bytes()) ||
      ::fsync(file.get()) != 0 || directory.get() < 0 || ::fsync(directory.get()) != 0) {
    const Error error = system_failed(path);
    ::unlink(path.c_str());  // made above; an incomplete one would block the next try
    return error;
  }
  return {};
}

}  // namespace gstack::core::store
