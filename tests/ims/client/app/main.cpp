// ims_client: the IMS side of a phone for tests, see Client. Reads commands from stdin, one per
// line, and writes events to stdout as JSON lines. Exit status 0 if every command worked, 128 + n
// after signal n.

#include <fmt/format.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "tests/ims/client/client.h"
#include "tests/ims/client/config.h"
#include "tests/ims/client/event_loop.h"
#include "tests/ims/client/rtp.h"
#include "tests/ims/client/socket_transport.h"
#include "tests/ims/client/text.h"
#include "tests/ims/client/xfrm.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;

constexpr std::string_view kUsage =
    "usage: ims_client CONFIG.yaml [TRACE]\n"
    "TRACE receives every SIP message. Commands:\n"
    "wait EVENT [SECONDS]       until the event came after the last wait; default 10\n"
    "sleep SECONDS\n"
    "quit                       the end of the input does the same\n";

// Runs the commands in order; "wait" and "sleep" hold back the ones after them.
class Script {
 public:
  Script(EventLoop& loop, Client& client) : loop_(loop), client_(client), pause_(loop.timers()) {}

  void stop() noexcept { finished_ = true; }
  bool finished() const noexcept { return finished_; }
  bool failed() const noexcept { return failed_; }

  void on_event(std::string_view name) {
    if (awaited_ == name) {
      awaited_.clear();
      pause_.stop();
      events_.clear();
    } else {
      events_.emplace_back(name);
    }
  }

  void open_input() {
    // A regular file is always ready and cannot be watched.
    watched_ = static_cast<bool>(loop_.add(STDIN_FILENO, EPOLLIN, [this](uint32_t) { read(); }));
    while (!watched_ && !ended_) read();
  }

  void run() {
    while (!finished_ && awaited_.empty() && !pause_.running() && !commands_.empty()) {
      const std::string line = std::move(commands_.front());
      commands_.pop_front();
      execute(line);
    }
    if (ended_ && commands_.empty() && awaited_.empty() && !pause_.running()) finished_ = true;
  }

 private:
  void read() {
    std::array<char, 4096> buffer{};
    const ssize_t size = ::read(STDIN_FILENO, buffer.data(), buffer.size());
    if (size > 0) {
      input_.append(buffer.data(), static_cast<size_t>(size));
    } else {
      ended_ = true;
      if (!input_.empty()) input_ += '\n';
      if (watched_) loop_.remove(STDIN_FILENO);
    }
    size_t end = 0;
    while ((end = input_.find('\n')) != std::string::npos) {
      commands_.push_back(input_.substr(0, end));
      input_.erase(0, end + 1);
    }
  }

  void execute(const std::string& line) {
    const std::vector<std::string_view> words = split(line, ' ');
    if (words.empty() || words[0].starts_with('#')) return;
    if (words[0] == "quit") {
      finished_ = true;
    } else if (words[0] == "sleep" && words.size() == 2) {
      const auto seconds = parse_seconds(words[1]);
      if (!seconds) return fail(line, "bad number of seconds");
      pause_.start(*seconds, [] {});
    } else if (words[0] == "wait" && (words.size() == 2 || words.size() == 3)) {
      const auto seconds = parse_seconds(words.size() == 3 ? words[2] : "10");
      if (!seconds) return fail(line, "bad number of seconds");
      const auto it = std::ranges::find(events_, words[1]);
      if (it != events_.end()) {
        events_.erase(events_.begin(), it + 1);
        return;
      }
      events_.clear();
      awaited_ = words[1];
      pause_.start(*seconds, [this, line] {
        awaited_.clear();
        fail(line, "timeout");
        finished_ = true;  // the commands after it rely on the event
      });
    } else if (const Result<void> done = client_.execute(line); !done) {
      fail(line, done.error().message);
    }
  }

  static std::optional<milliseconds> parse_seconds(std::string_view text) {
    std::string_view fraction = text;
    const auto whole = parse_number<uint32_t>(take_until(fraction, '.'));
    if (!whole || *whole > 1'000'000 || fraction.size() > 3) return std::nullopt;
    std::string digits(fraction);
    digits.resize(3, '0');
    const auto rest = parse_number<uint32_t>(digits);
    if (!rest) return std::nullopt;
    return milliseconds(*whole * 1000ULL + *rest);
  }

  void fail(const std::string& line, const std::string& reason) {
    failed_ = true;
    fmt::print(stderr, "ims_client: {}: {}\n", line, reason);
  }

  EventLoop& loop_;
  Client& client_;
  Timer pause_;
  std::string input_;
  std::deque<std::string> commands_;
  std::deque<std::string> events_;  // since the last wait
  std::string awaited_;
  bool watched_ = false;
  bool ended_ = false;
  bool finished_ = false;
  bool failed_ = false;
};

// Turns the signals that end a program into an orderly end: SAs and policies outlive a process.
class EndSignals {
 public:
  explicit EndSignals(EventLoop& loop) : loop_(loop) {
    sigemptyset(&signals_);
    for (const int number : {SIGTERM, SIGINT, SIGHUP, SIGQUIT}) sigaddset(&signals_, number);
    pthread_sigmask(SIG_BLOCK, &signals_, nullptr);
    static_cast<void>(std::signal(SIGPIPE, SIG_IGN));  // a closed output shows up in fflush()
  }
  ~EndSignals() {
    if (fd_.get() >= 0) loop_.remove(fd_.get());
  }
  EndSignals(const EndSignals&) = delete;
  EndSignals& operator=(const EndSignals&) = delete;

  Result<void> watch(std::function<void()> on_signal) {
    fd_ = FileDescriptor(signalfd(-1, &signals_, SFD_NONBLOCK | SFD_CLOEXEC));
    if (fd_.get() < 0) return socket_error("signalfd", errno);
    return loop_.add(fd_.get(), EPOLLIN, [this, stop = std::move(on_signal)](uint32_t) {
      signalfd_siginfo info{};
      if (read(fd_.get(), &info, sizeof(info)) != sizeof(info)) return;
      number_ = static_cast<int>(info.ssi_signo);
      stop();
    });
  }
  int number() const noexcept { return number_; }  // 0: none came

 private:
  EventLoop& loop_;
  sigset_t signals_{};
  FileDescriptor fd_;
  int number_ = 0;
};

int fail_start(const Error& error) {
  fmt::print(stderr, "ims_client: {}\n", error.message);
  return 2;
}

// Not decltype(&std::fclose): glibc 2.39 gives fclose attributes, which g++ drops with a warning.
struct CloseFile {
  void operator()(std::FILE* file) const { std::fclose(file); }
};

int run(const char* config_path, const char* trace_path) {
  Result<ClientConfig> loaded = load_config(config_path);
  if (!loaded) return fail_start(loaded.error());
  ClientConfig& config = loaded.value();
  if (config.address.empty()) {
    Result<std::string> address = interface_address(config.interface);
    if (!address) return fail_start(address.error());
    config.address = address.value();
  }
  std::unique_ptr<std::FILE, CloseFile> trace(trace_path != nullptr ? std::fopen(trace_path, "we")
                                                                    : nullptr);
  if (trace_path != nullptr && !trace) return fail_start(socket_error(trace_path, errno));

  EventLoop loop;
  if (const Result<void> opened = loop.open(); !opened) return fail_start(opened.error());
  EndSignals signals(loop);  // before the first SA, and gone after the last one
  const LocalAddress local{.address = config.address, .interface = config.interface};
  const auto start = loop.timers().now();
  SocketTransport transport(
      loop, local, config.pcscf, [&](bool sent, const Flow& flow, std::string_view message) {
        if (!trace) return;
        const std::chrono::duration<double> time = loop.timers().now() - start;
        fmt::print(trace.get(), "--- {:.3f} {} {} {} {} {}\n{}\n", time.count(),
                   flow.protocol == Protocol::udp ? "udp" : "tcp", flow.local_port,
                   sent ? "->" : "<-", flow.remote_port,
                   flow.local_port == config.port ? "unprotected" : "esp", message);
        std::fflush(trace.get());
      });
  XfrmDatabase xfrm(config.address, config.pcscf);
  if (config.security == SecurityMode::ipsec) {
    if (const Result<void> opened = xfrm.open(); !opened) return fail_start(opened.error());
  }

  Script* script = nullptr;
  Client client(
      config, loop.timers(), transport, xfrm,
      [&] { return RtpSession::open(loop, local, config.rtp_port); },
      [&](std::string_view name, const std::string& line) {
        static_cast<void>(std::fputs((line + '\n').c_str(), stdout));
        const bool written = std::fflush(stdout) == 0;
        if (script == nullptr) return;
        script->on_event(name);
        if (!written) script->stop();  // nobody listens any more
      });
  Script commands(loop, client);
  script = &commands;
  transport.set_receiver(
      {.on_message = [&](const SipMessage& message,
                         const Flow& flow) { client.on_message(message, flow); },
       .on_broken = [&](const Flow& flow) { client.on_broken(flow); },
       .on_invalid = [&](const std::string& reason,
                         const Flow& flow) { client.on_invalid(reason, flow); }});
  if (const Result<void> watched = signals.watch([&] { commands.stop(); }); !watched) {
    return fail_start(watched.error());
  }
  if (const Result<void> opened = client.start(); !opened) return fail_start(opened.error());
  commands.open_input();
  while (true) {
    commands.run();
    if (commands.finished()) break;
    loop.run_once(std::chrono::seconds(1));
  }
  if (signals.number() != 0) return 128 + signals.number();
  return commands.failed() ? 1 : 0;
}

}  // namespace
}  // namespace gstack::ims_client

int main(int argc, char** argv) {
  using namespace gstack::ims_client;
  if (argc < 2 || argc > 3 || std::string_view(argv[1]) == "--help") {
    fmt::print(stderr, "{}{}\n", kUsage, Client::help());
    return 2;
  }
  return run(argv[1], argc == 3 ? argv[2] : nullptr);
}
