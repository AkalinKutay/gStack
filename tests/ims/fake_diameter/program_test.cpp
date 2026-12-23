#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include "tests/ims/fake_diameter/config.h"
#include "tests/ims/fake_diameter/cscf.h"
#include "tests/ims/fake_diameter/node_fixture.h"

extern char** environ;

namespace gstack::fake_diameter {
namespace {

using std::chrono::seconds;

// Reads a descriptor line by line.
class LineReader {
 public:
  explicit LineReader(int fd) : fd_(fd) {}
  // Empty after 10 s without a line.
  std::string next() {
    while (buffer_.find('\n') == std::string::npos) {
      pollfd polled{fd_, POLLIN, 0};
      if (::poll(&polled, 1, 10000) != 1) return {};
      std::array<char, 4096> chunk{};
      const ssize_t size = ::read(fd_, chunk.data(), chunk.size());
      if (size <= 0) return {};
      buffer_.append(chunk.data(), static_cast<size_t>(size));
    }
    const size_t end = buffer_.find('\n');
    std::string line = buffer_.substr(0, end);
    buffer_.erase(0, end + 1);
    return line;
  }
  std::string next_with(std::string_view text) {
    while (true) {
      std::string line = next();
      if (line.empty() || line.find(text) != std::string::npos) return line;
    }
  }

 private:
  int fd_;
  std::string buffer_;
};

class ProgramTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "fake_diameter.XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
  }
  void TearDown() override {
    if (child_ > 0) {
      ::kill(child_, SIGKILL);
      ::waitpid(child_, nullptr, 0);
    }
    std::filesystem::remove_all(directory_);
  }

  // Standard output of the program goes to output_.
  void run(const std::string& yaml) {
    const std::string path = directory_ / "config.yaml";
    std::ofstream(path) << yaml;
    std::array<int, 2> pipe{};
    ASSERT_EQ(::pipe2(pipe.data(), O_CLOEXEC), 0);
    output_ = Fd(pipe[0]);
    const Fd input(pipe[1]);
    posix_spawn_file_actions_t actions;
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawn_file_actions_adddup2(&actions, input.get(), STDOUT_FILENO);
    std::string program = GSTACK_FAKE_DIAMETER_PROGRAM;
    std::string argument = path;
    std::array<char*, 3> arguments{program.data(), argument.data(), nullptr};
    ASSERT_EQ(::posix_spawn(&child_, program.c_str(), &actions, nullptr, arguments.data(), environ),
              0);
    ::posix_spawn_file_actions_destroy(&actions);
  }
  int exit_status() {
    int status = 0;
    ::waitpid(child_, &status, 0);
    child_ = 0;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }

  std::filesystem::path directory_;
  Fd output_;
  pid_t child_ = 0;
};

std::string example() {
  const std::ifstream file(GSTACK_FAKE_DIAMETER_EXAMPLE);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

TEST(ProgramConfig, ReadsTheExample) {
  const Result<ProgramConfig> config = load_config(GSTACK_FAKE_DIAMETER_EXAMPLE);
  ASSERT_TRUE(config) << config.error().message;
  const Server::Config& server = config.value().server;
  EXPECT_EQ(server.node.realm, "ims.mnc001.mcc001.3gppnetwork.org");
  EXPECT_EQ(server.node.origin_host, "core.ims.mnc001.mcc001.3gppnetwork.org");
  EXPECT_EQ(server.node.idle_timeout, seconds(15));
  EXPECT_EQ(server.listen, "127.0.0.1");
  EXPECT_EQ(server.port, 3868);
  EXPECT_EQ(server.control, "");
  ASSERT_EQ(config.value().subscribers.size(), 2U);
  const Subscriber& subscriber = config.value().subscribers[0];
  EXPECT_EQ(subscriber.keys.k, set_1_keys().k);
  EXPECT_EQ(subscriber.keys.opc, set_1_keys().opc);  // from OP
  EXPECT_EQ(to_hex(subscriber.amf), "0000");
  EXPECT_EQ(subscriber.sqn, 0U);
  ASSERT_EQ(subscriber.identities.size(), 3U);
  EXPECT_EQ(subscriber.identities[1].uri, "tel:+447700900123");
  EXPECT_FALSE(subscriber.identities[1].barred);
  EXPECT_TRUE(subscriber.identities[2].barred);
  // OPc of test set 3: TS 35.208 V17.0.0 4.3.3
  EXPECT_EQ(to_hex(config.value().subscribers[1].keys.opc), "1006020f0a478bf6b699f15c062e42b3");
}

TEST(ProgramConfig, ReadsEveryKey) {
  const Result<ProgramConfig> config = parse_config(R"(
realm: ims.test
listen: 127.0.0.2
port: 13868
control: /run/x.sock
idle_timeout_ms: 2500
subscribers:
  - private_identity: a@ims.test
    k: 465b5ce8b199b49faa5f0a2ee238a6bc
    opc: cd63cb71954a9f4e48a5994e37a02baf
    amf: "8001"
    sqn: "ff9bb4d0b607"
    public_identities: []
)");
  ASSERT_TRUE(config) << config.error().message;
  EXPECT_EQ(config.value().server.listen, "127.0.0.2");
  EXPECT_EQ(config.value().server.port, 13868);
  EXPECT_EQ(config.value().server.control, "/run/x.sock");
  EXPECT_EQ(config.value().server.node.idle_timeout, std::chrono::milliseconds(2500));
  EXPECT_EQ(to_hex(config.value().subscribers.at(0).amf), "8001");
  EXPECT_EQ(config.value().subscribers.at(0).sqn, 0xff9bb4d0b607U);
}

TEST(ProgramConfig, RejectsErrors) {
  const std::string subscriber =
      "realm: ims.test\nsubscribers:\n  - private_identity: a\n    public_identities: []\n";
  for (const std::string& yaml : {
           std::string("realm: ims.test"),
           std::string("subscribers: []"),
           std::string("realm: ims.test\nsubscribers: []\nporrt: 1"),
           std::string("realm: ims.test\nsubscribers: []\nport: 70000"),
           std::string("just text"),
           subscriber + "    k: 00\n    opc: 00000000000000000000000000000000\n",
           subscriber + "    k: 00000000000000000000000000000000\n",
           subscriber + "    k: 00000000000000000000000000000000\n"
                        "    op: 00000000000000000000000000000000\n"
                        "    opc: 00000000000000000000000000000000\n",
       }) {
    EXPECT_FALSE(parse_config(yaml)) << yaml;
  }
  EXPECT_FALSE(load_config("/nonexistent.yaml"));
}

TEST_F(ProgramTest, ServesAndTakesCommands) {
  const std::string control = directory_ / "control.sock";
  std::string yaml = example();
  yaml.replace(yaml.find("port: 3868"), 10, "port: 0   ");
  run(yaml + "\ncontrol: " + control + "\n");
  LineReader events(output_.get());
  const std::string listening = events.next_with("\"listening\"");
  const size_t at = listening.find("\"port\":");
  ASSERT_NE(at, std::string::npos) << listening;
  const auto port = static_cast<uint16_t>(std::stoi(listening.substr(at + 7)));

  const std::string realm = "ims.mnc001.mcc001.3gppnetwork.org";
  CscfRequests pcscf("pcscf." + realm, realm, kRxApplication);
  CscfConnection rx;
  ASSERT_TRUE(rx.connect("127.0.0.1", port));
  ASSERT_TRUE(rx.send(pcscf.capabilities_exchange()));
  ASSERT_TRUE(rx.receive(seconds(10)));
  EXPECT_FALSE(events.next_with("\"link_up\"").empty());
  ASSERT_TRUE(rx.send(pcscf.aa("s1", "sip:a@b", "10.46.0.10", {})));
  ASSERT_TRUE(rx.receive(seconds(10)));

  const Fd client(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  sockaddr_un name{};
  name.sun_family = AF_UNIX;
  std::ranges::copy(control, name.sun_path);
  ASSERT_EQ(::connect(client.get(), reinterpret_cast<const sockaddr*>(&name), sizeof name), 0);
  LineReader replies(client.get());
  const auto command = [&](std::string line) {
    line += '\n';
    EXPECT_EQ(::write(client.get(), line.data(), line.size()), static_cast<ssize_t>(line.size()));
    return replies.next();
  };
  EXPECT_EQ(command("sessions"),
            R"({"ok":true,"sessions":[{"id":"s1","framed_ip":"10.46.0.10"}]})");
  EXPECT_EQ(command("asr s1"), R"({"ok":true})");
  const Result<Message> asr = rx.receive(seconds(10));
  ASSERT_TRUE(asr);
  EXPECT_TRUE(asr.value().is(Command::abort_session));
  EXPECT_EQ(command("asr"), R"({"ok":false,"error":"usage: asr <session-id> [<abort-cause>]"})");

  ::kill(child_, SIGTERM);
  EXPECT_EQ(exit_status(), 0);
}

TEST_F(ProgramTest, ExitsOnABadConfiguration) {
  run("realm: ims.test\n");
  EXPECT_EQ(exit_status(), 2);
}

}  // namespace
}  // namespace gstack::fake_diameter
