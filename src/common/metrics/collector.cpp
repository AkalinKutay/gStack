// The "metrics" thread: file and Unix socket output.

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#include "common/buffer/notifier.h"
#include "common/metrics/metrics.h"
#include "common/metrics/registry.h"

namespace gstack::metrics {
namespace {

constexpr int64_t kNsPerMs = 1'000'000;
constexpr size_t kMaxClients = 8;

int64_t clock_ns(clockid_t clock) noexcept {
  timespec now{};
  clock_gettime(clock, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

std::string describe(int error) { return std::generic_category().message(error); }

Error failure(const std::string& path, const char* what, int error) {
  return {error == EACCES || error == EPERM ? Errc::permission_denied : Errc::io_error,
          "metrics: " + path + ": " + what + ": " + describe(error)};
}

class Descriptor {
 public:
  Descriptor() noexcept = default;
  explicit Descriptor(int fd) noexcept : fd_(fd) {}
  Descriptor(Descriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Descriptor& operator=(Descriptor&& other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  ~Descriptor() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }
  int get() const noexcept { return fd_; }
  explicit operator bool() const noexcept { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

const sockaddr* generic(const sockaddr_un& address) noexcept {
  return reinterpret_cast<const sockaddr*>(&address);
}

// Listening socket at a path. Removes the path when it ends.
class Listener {
 public:
  Listener() = default;
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  ~Listener() {
    if (socket_) {
      unlink(address_.sun_path);
    }
  }

  std::optional<Error> open(const std::string& path) {
    if (path.size() >= sizeof(address_.sun_path)) {
      return Error{Errc::invalid_argument, "metrics: " + path + ": the socket path is too long"};
    }
    address_.sun_family = AF_UNIX;
    std::copy(path.begin(), path.end(), address_.sun_path);
    if (std::optional<Error> error = remove_stale(path)) {
      return error;
    }
    Descriptor listener(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener || bind(listener.get(), generic(address_), sizeof(address_)) != 0) {
      return failure(path, "cannot create the socket", errno);
    }
    socket_ = std::move(listener);
    if (listen(socket_.get(), kMaxClients) != 0) {
      return failure(path, "cannot listen", errno);
    }
    return std::nullopt;
  }

  // Invalid if nobody waits.
  Descriptor accept() const noexcept {
    return Descriptor(accept4(socket_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
  }

  explicit operator bool() const noexcept { return static_cast<bool>(socket_); }

 private:
  // A process that was killed leaves its socket behind. One that still answers must keep it.
  std::optional<Error> remove_stale(const std::string& path) const {
    struct stat status {};
    if (lstat(address_.sun_path, &status) != 0) {
      return errno == ENOENT ? std::nullopt : std::optional(failure(path, "cannot check", errno));
    }
    if (!S_ISSOCK(status.st_mode)) {
      return Error{Errc::invalid_argument, "metrics: " + path + ": exists and is not a socket"};
    }
    const Descriptor probe(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!probe) {
      return failure(path, "cannot create a socket", errno);
    }
    if (connect(probe.get(), generic(address_), sizeof(address_)) == 0 || errno != ECONNREFUSED) {
      return Error{Errc::no_resource, "metrics: " + path + ": another process uses the socket"};
    }
    if (unlink(address_.sun_path) != 0) {
      return failure(path, "cannot remove the old socket", errno);
    }
    return std::nullopt;
  }

  sockaddr_un address_{};
  Descriptor socket_;
};

class Collector {
 public:
  explicit Collector(const Config& config) : config_(config) {}

  std::optional<Error> open() {
    if (config_.period_ms == 0) {
      return Error{Errc::invalid_argument, "metrics: the period must not be 0"};
    }
    if (!config_.jsonl_path.empty()) {
      file_ =
          Descriptor(::open(config_.jsonl_path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC,
                            S_IRUSR | S_IWUSR | S_IRGRP));
      if (!file_) {
        return failure(config_.jsonl_path, "cannot open", errno);
      }
    }
    return config_.socket_path.empty() ? std::nullopt : listener_.open(config_.socket_path);
  }

  std::optional<Error> start(const rt::ThreadSpec& spec) {
    Result<rt::Thread> thread = rt::Thread::start(
        spec,
        [](void* self, const std::atomic<bool>& stop) noexcept {
          static_cast<Collector*>(self)->run(stop);
        },
        this);
    if (!thread) {
      return thread.error();
    }
    thread_.emplace(std::move(thread).value());
    return std::nullopt;
  }

  void stop() noexcept {
    thread_->request_stop();
    wake_.notify();
    thread_->join();
  }

 private:
  void run(const std::atomic<bool>& stop) {
    const int64_t period = int64_t{config_.period_ms} * kNsPerMs;
    int64_t next = clock_ns(CLOCK_MONOTONIC) + period;
    while (true) {
      const uint32_t seen = wake_.prepare();
      if (stop.load(std::memory_order_acquire)) {
        break;
      }
      if (!wake_.wait_until(seen, next)) {
        write_line();
        // After a long stop of the machine: one line, not one for every period missed.
        next = std::max(next, clock_ns(CLOCK_MONOTONIC) - period) + period;
      }
    }
    write_line();
  }

  void write_line() {
    const std::string line =
        detail::to_json(detail::Registry::instance(), clock_ns(CLOCK_REALTIME) / kNsPerMs);
    if (file_) {
      write_file(line);
    }
    if (listener_) {
      send_to_clients(line);
    }
  }

  void write_file(std::string_view line) {
    while (!line.empty()) {
      const ssize_t n = write(file_.get(), line.data(), line.size());
      if (n >= 0) {
        line.remove_prefix(static_cast<size_t>(n));
        file_failed_ = false;
      } else if (errno != EINTR) {
        if (!std::exchange(file_failed_, true)) {  // a full disk: once, not every period
          std::fprintf(stderr, "error: metrics: %s: cannot write: %s\n", config_.jsonl_path.c_str(),
                       describe(errno).c_str());
        }
        return;
      }
    }
  }

  void send_to_clients(std::string_view line) {
    while (Descriptor client = listener_.accept()) {
      if (clients_.size() < kMaxClients) {
        clients_.push_back(std::move(client));
      }
    }
    // Half a line would spoil the next one, so a client whose buffer is full is given up.
    std::erase_if(clients_, [line](const Descriptor& client) {
      return send(client.get(), line.data(), line.size(), MSG_NOSIGNAL | MSG_DONTWAIT) !=
             static_cast<ssize_t>(line.size());
    });
  }

  Config config_;
  Descriptor file_;
  bool file_failed_ = false;
  Listener listener_;
  std::vector<Descriptor> clients_;
  Notifier wake_{0};
  std::optional<rt::Thread> thread_;
};

std::mutex lifecycle;
std::unique_ptr<Collector> collector_running;

// A main() that returns without shutdown(), for example after a failed start, must not wait for the
// thread forever.
struct AtExit {
  AtExit() = default;
  AtExit(const AtExit&) = delete;
  AtExit& operator=(const AtExit&) = delete;
  ~AtExit() { shutdown(); }
};
const AtExit at_exit;  // destroyed before what is above

}  // namespace

Result<void> start(const Config& config, const rt::ThreadSpec& collector) {
  const std::lock_guard lock(lifecycle);
  if (collector_running != nullptr) {
    return Error{Errc::invalid_state, "metrics: already started"};
  }
  if (config.jsonl_path.empty() && config.socket_path.empty()) {
    return {};
  }
  auto created = std::make_unique<Collector>(config);
  std::optional<Error> error = created->open();
  if (!error) {
    error = created->start(collector);
  }
  if (error) {
    return *std::move(error);
  }
  collector_running = std::move(created);
  return {};
}

void shutdown() noexcept {
  const std::lock_guard lock(lifecycle);
  if (collector_running != nullptr) {
    collector_running->stop();
    collector_running.reset();
  }
}

}  // namespace gstack::metrics
