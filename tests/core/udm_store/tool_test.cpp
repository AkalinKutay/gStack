#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "tests/core/udm_store/support.h"

// Runs gstack-subscriber as its users do.
namespace gstack::core {
namespace {

using testing::hex;
using testing::kK;
using testing::kOpc;
using testing::kOtherSupi;
using testing::kSupi;
using testing::RawDatabase;
using testing::StoreDirectory;
using testing::unhex;
using testing::write_file;

const std::string kKeys = std::string(kK) + "\n" + std::string(kOpc) + "\n";
constexpr const char* kLongK = "fffefdfcfbfaf9f8f7f6f5f4f3f2f1f0efeeedecebeae9e8e7e6e5e4e3e2e1e0";
constexpr const char* kTopc = "bd04d9530e87513c5d837ac2ad954623a8e2330c115305a73eb45d1f40cccbff";
constexpr const char* kIsimK = "0396eb317b6d1c36f19c1c84cd6ffd16";
constexpr const char* kIsimOpc = "53c15671c60a4b731c55b4a441c0bde2";
// TS 33.501 V17.16.0 C.4.3.1 and C.4.4.1
constexpr const char* kPrivateA =
    "c53c22208b61860b06c62e5406a7b330c2b577aa5558981510d128247d38bd1d";
constexpr const char* kPublicA = "5a8d38864820197c3394b92613b20b91633cbd897119273bf8e4a6f4eec0a650";
constexpr const char* kPrivateB =
    "F1AB1074477EBCC7F554EA1C5FC368B1616730155E0041AC447D6301975FECDA";
constexpr const char* kPublicB =
    "0272da71976234ce833a6907425867b82e074d44ef907dfb4b3e21c1c2256ebcd1";

struct Output {
  int status = -1;
  std::string out, err;
};

void set_signal(int signal, void (*handler)(int)) {
  struct sigaction action {};
  action.sa_handler = handler;
  GSTACK_ASSERT(::sigaction(signal, &action, nullptr) == 0);
}

class Tool : public ::testing::Test {
 protected:
  // The tool may end before it has read its input. Writing is an error then, not the end.
  static void SetUpTestSuite() { set_signal(SIGPIPE, SIG_IGN); }

  // Every output is searched for keys, whatever the test is about.
  // out_fd: instead of the pipe for standard output
  Output run(std::vector<std::string> arguments, const std::string& input = "", int out_fd = -1) {
    arguments.insert(arguments.begin(), {"--db", directory_.files().database, "--key-file",
                                         directory_.files().key_file});
    return run_plain(arguments, input, out_fd);
  }

  Output run_plain(const std::vector<std::string>& arguments, const std::string& input = "",
                   int out_fd = -1) {
    std::array<int, 2> in{}, out{}, err{};
    GSTACK_ASSERT(::pipe(in.data()) == 0 && ::pipe(out.data()) == 0 && ::pipe(err.data()) == 0);
    const pid_t child = ::fork();
    GSTACK_ASSERT(child >= 0);
    if (child == 0) {
      ::dup2(in[0], STDIN_FILENO);
      ::dup2(out_fd >= 0 ? out_fd : out[1], STDOUT_FILENO);
      ::dup2(err[1], STDERR_FILENO);
      for (const int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) {
        ::close(fd);
      }
      exec(arguments);
    }
    ::close(in[0]);
    ::close(out[1]);
    ::close(err[1]);
    Output result;
    exchange(in[1], input, {{{out[0], &result.out}, {err[0], &result.err}}});
    result.status = wait_for(child);
    expect_no_keys(result.out + result.err);
    return result;
  }

  // The same with a terminal, into which `input` is typed.
  Output run_in_terminal(std::vector<std::string> arguments, const std::string& input) {
    arguments.insert(arguments.begin(), {"--db", directory_.files().database, "--key-file",
                                         directory_.files().key_file});
    int terminal = -1;
    const pid_t child = ::forkpty(&terminal, nullptr, nullptr, nullptr);
    GSTACK_ASSERT(child >= 0);
    if (child == 0) {
      exec(arguments);
    }
    Output result;
    size_t typed = 0;
    size_t prompts = 0;
    std::array<char, 512> buffer{};
    for (;;) {
      const ssize_t count = ::read(terminal, buffer.data(), buffer.size());
      if (count <= 0) {
        break;  // EIO: the tool has closed the terminal
      }
      result.out.append(buffer.data(), static_cast<size_t>(count));
      // Types a line at every prompt, as a person would: earlier input is discarded.
      const auto seen = static_cast<size_t>(std::count(result.out.begin(), result.out.end(), ':'));
      if (seen > prompts && typed < input.size()) {
        prompts = seen;
        const size_t end = input.find('\n', typed) + 1;
        GSTACK_ASSERT(::write(terminal, input.data() + typed, end - typed) ==
                      static_cast<ssize_t>(end - typed));
        typed = end;
      }
    }
    ::close(terminal);
    result.status = wait_for(child);
    expect_no_keys(result.out);
    return result;
  }

  void ok(const Output& run) { EXPECT_EQ(run.status, 0) << run.err << run.out; }
  void fails(const Output& run, int status, const std::string& message) {
    EXPECT_EQ(run.status, status) << run.err;
    EXPECT_EQ(run.out, "");
    EXPECT_EQ(run.err, "gstack-subscriber: " + message + "\n");
  }
  void add(const Supi& supi = kSupi) { ok(run({"add", "--supi", supi.imsi}, kKeys)); }
  std::string query(const std::string& sql) {
    return RawDatabase(directory_.files().database).query(sql);
  }
  std::unique_ptr<SubscriberDatabase> store() const { return directory_.open(); }

  const StoreDirectory directory_;

  [[noreturn]] static void exec(const std::vector<std::string>& arguments) {
    set_signal(SIGPIPE, SIG_DFL);  // the tool must not inherit it
    std::vector<std::string> words{"gstack-subscriber"};
    words.insert(words.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    argv.reserve(words.size() + 1);
    for (std::string& word : words) {
      argv.push_back(word.data());
    }
    argv.push_back(nullptr);
    ::execv(GSTACK_SUBSCRIBER_TOOL, argv.data());
    ::_exit(127);
  }

 private:
  struct Source {
    int fd;
    std::string* text;
  };
  // Writes the input and reads both outputs at the same time, so that no size of them can block
  // either side. The tool need not read its input: EPIPE ends the writing then. Closes all three.
  static void exchange(int in, std::string_view input, const std::array<Source, 2>& sources) {
    GSTACK_ASSERT(::fcntl(in, F_SETFL, O_NONBLOCK) == 0);
    std::array<pollfd, 3> events{
        {{in, POLLOUT, 0}, {sources[0].fd, POLLIN, 0}, {sources[1].fd, POLLIN, 0}}};
    const auto finish = [](pollfd& event) {
      ::close(event.fd);
      event.fd = -1;  // poll() skips it
    };
    std::array<char, 4096> buffer{};
    while (events[0].fd >= 0 || events[1].fd >= 0 || events[2].fd >= 0) {
      if (input.empty() && events[0].fd >= 0) {
        finish(events[0]);
        continue;
      }
      GSTACK_ASSERT(::poll(events.data(), events.size(), -1) > 0 || errno == EINTR);
      if (events[0].fd >= 0 && events[0].revents != 0) {
        const ssize_t count = ::write(in, input.data(), input.size());
        if (count >= 0) {
          input.remove_prefix(static_cast<size_t>(count));
        } else if (errno == EPIPE) {
          input = {};
        } else {
          GSTACK_ASSERT(errno == EAGAIN || errno == EINTR);
        }
      }
      for (size_t i = 0; i < sources.size(); ++i) {
        pollfd& event = events[i + 1];
        if (event.fd < 0 || event.revents == 0) {
          continue;
        }
        const ssize_t count = ::read(event.fd, buffer.data(), buffer.size());
        GSTACK_ASSERT(count >= 0 || errno == EINTR);
        if (count > 0) {
          sources[i].text->append(buffer.data(), static_cast<size_t>(count));
        } else if (count == 0) {
          finish(event);
        }
      }
    }
  }
  static int wait_for(pid_t child) {
    int status = 0;
    GSTACK_ASSERT(::waitpid(child, &status, 0) == child);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  static void expect_no_keys(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (std::string key : {std::string(kK), std::string(kOpc), std::string(kLongK),
                            std::string(kTopc), std::string(kIsimK), std::string(kIsimOpc),
                            std::string(kPrivateA), std::string(kPrivateB)}) {
      std::transform(key.begin(), key.end(), key.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      // Eight digits are enough to recognize a part of a key.
      for (size_t i = 0; i + 8 <= key.size(); i += 4) {
        EXPECT_EQ(text.find(key.substr(i, 8)), std::string::npos) << "part of a key in: " << text;
      }
      const Bytes octets = unhex(key);
      EXPECT_EQ(text.find(std::string(octets.begin(), octets.end())), std::string::npos);
    }
  }
};

// ---- Subscribers ----

TEST_F(Tool, AddWithDefaults) {
  add();
  struct stat status {};
  ASSERT_EQ(::stat(directory_.files().database.c_str(), &status), 0);
  EXPECT_EQ(status.st_mode & 0777, 0600U);
  const Result<AkaRecord> aka = store()->aka_record(kSupi, AuthApp::usim);
  ASSERT_TRUE(aka);
  EXPECT_EQ(hex(aka.value().keys.k.bytes()), kK);
  EXPECT_EQ(hex(aka.value().keys.opc.bytes()), kOpc);
  const Output list = run({"list"});
  ok(list);
  EXPECT_EQ(list.out,
            "supi=001010000000001 algorithm=milenage tuak_iterations=1 res_len=8 amf_field=8000"
            " sqn=0 ue_ambr_dl=1000000000 ue_ambr_ul=1000000000 blocked=no ims=no\n"
            "  slice=1 default=yes\n"
            "  session slice=1 dnn=internet type=ipv4 ambr_dl=1000000000 ambr_ul=1000000000 5qi=9"
            " arp=8 arp_can_preempt=no arp_preemptable=no up_integrity=config up_ciphering=config"
            " ipv4=none default=yes\n");
  fails(run({"add", "--supi", kSupi.imsi}, kKeys), 1, "exists already: subscriber.supi");
}

TEST_F(Tool, AddWithEveryOption) {
  ok(run({"add", "--supi", kSupi.imsi, "--algorithm", "tuak", "--tuak-iterations", "2", "--res-len",
          "16", "--amf-field", "B9b9", "--sqn", "281474976710655", "--ue-ambr-dl", "4000000000000",
          "--ue-ambr-ul", "1000", "--blocked", "yes"},
         std::string("  ") + kLongK + " \r\n" + kTopc));  // no newline at the end
  EXPECT_EQ(query("SELECT algorithm, tuak_iterations, res_len, amf_field, sqn, ue_ambr_dl,"
                  " ue_ambr_ul, blocked FROM subscriber"),
            "tuak|2|16|47545|281474976710655|4000000000000|1000|1");
  const AkaRecord aka = store()->aka_record(kSupi, AuthApp::usim).value();
  EXPECT_EQ(hex(aka.keys.k.bytes()), kLongK);
  EXPECT_EQ(hex(aka.keys.opc.bytes()), kTopc);
}

TEST_F(Tool, SetSubscriber) {
  add();
  ok(run({"set", "--supi", kSupi.imsi, "--ue-ambr-dl", "5000000", "--blocked", "yes"}));
  EXPECT_EQ(query("SELECT sqn, ue_ambr_dl, ue_ambr_ul, blocked FROM subscriber"),
            "0|5000000|1000000000|1");
  ok(run({"set", "--supi", kSupi.imsi, "--keys"}, std::string(kIsimK) + "\n" + kIsimOpc + "\n"));
  EXPECT_EQ(hex(store()->aka_record(kSupi, AuthApp::usim).value().keys.k.bytes()), kIsimK);
  fails(run({"set", "--supi", kSupi.imsi}), 2, "nothing to change");
  fails(run({"set", "--supi", kSupi.imsi, "--algorithm", "tuak"}), 2,
        "--algorithm: another algorithm needs new keys, with --keys");
  fails(run({"set", "--supi", kOtherSupi.imsi, "--blocked", "yes"}), 1, "no such subscriber");
}

// A rule of the database is told by the name of the option, before the keys are asked for.
TEST_F(Tool, LimitsOfTheAlgorithms) {
  const std::string res_len = "--res-len: must be 8 with --algorithm milenage";
  const std::string iterations = "--tuak-iterations: must be 1 with --algorithm milenage";
  fails(run({"add", "--supi", kSupi.imsi, "--res-len", "16"}), 2, res_len);
  fails(run({"add", "--supi", kSupi.imsi, "--tuak-iterations", "2"}), 2, iterations);
  EXPECT_FALSE(std::filesystem::exists(directory_.files().database));
  add();
  fails(run({"set", "--supi", kSupi.imsi, "--res-len", "4"}), 2, res_len);
  const std::string tuak_keys = std::string(kLongK) + "\n" + kTopc + "\n";
  ok(run({"set", "--supi", kSupi.imsi, "--algorithm", "tuak", "--res-len", "4", "--tuak-iterations",
          "3", "--keys"},
         tuak_keys));
  ok(run({"set", "--supi", kSupi.imsi, "--res-len", "16"}));  // the record has TUAK
  fails(run({"set", "--supi", kSupi.imsi, "--algorithm", "milenage", "--keys"}, kKeys), 2, res_len);
  fails(run({"set", "--supi", kSupi.imsi, "--algorithm", "milenage", "--res-len", "8", "--keys"},
            kKeys),
        2, iterations);
  ok(run({"set", "--supi", kSupi.imsi, "--algorithm", "milenage", "--res-len", "8",
          "--tuak-iterations", "1", "--keys"},
         kKeys));
}

TEST_F(Tool, DamagedSubscriberCanBeRepairedOrDeleted) {
  add();
  const char* const damage = "UPDATE subscriber SET k_enc = zeroblob(44)";
  RawDatabase(directory_.files().database).run(damage);
  ok(run({"list"}));
  ok(run({"set", "--supi", kSupi.imsi, "--keys"}, kKeys));
  EXPECT_TRUE(store()->aka_record(kSupi, AuthApp::usim));
  RawDatabase(directory_.files().database).run(damage);
  ok(run({"del", "--supi", kSupi.imsi}));
}

TEST_F(Tool, OneDefaultSliceStays) {
  add();
  const std::string supi = kSupi.imsi;
  fails(run({"del", "--supi", supi, "--slice", "1"}), 1, "a subscriber needs a default slice");
  fails(run({"set", "--supi", supi, "--slice", "1", "--default", "no"}), 1,
        "a subscriber needs a default slice");
  for (int sd = 0; sd < 15; ++sd) {
    ok(run({"add", "--supi", supi, "--slice", "2-0000" + std::to_string(10 + sd)}));
  }
  fails(run({"add", "--supi", supi, "--slice", "3"}), 1, "a subscriber has at most 16 slices");
}

TEST_F(Tool, SlicesAndSessions) {
  add();
  const std::string supi = kSupi.imsi;
  ok(run({"add", "--supi", supi, "--slice", "2-0000aB"}));
  ok(run({"set", "--supi", supi, "--slice", "2-0000AB", "--default", "yes"}));
  EXPECT_EQ(query("SELECT sst, sd, is_default FROM nssai"), "1|16777215|1\n2|171|1");
  ok(run({"add",       "--supi",
          supi,        "--slice",
          "2-0000AB",  "--dnn",
          "lab.net",   "--ambr-dl",
          "2000",      "--ambr-ul",
          "3000",      "--5qi",
          "7",         "--arp",
          "3",         "--arp-can-preempt",
          "yes",       "--arp-preemptable",
          "yes",       "--up-integrity",
          "required",  "--up-ciphering",
          "preferred", "--ipv4",
          "10.45.0.9", "--default",
          "yes"}));
  const std::string columns =
      "SELECT sst, sd, dnn, ambr_dl, ambr_ul, five_qi, arp, arp_can_preempt, arp_preemptable,"
      " up_integrity, up_ciphering, static_ipv4, is_default FROM session WHERE dnn = 'lab.net'";
  EXPECT_EQ(query(columns), "2|171|lab.net|2000|3000|7|3|1|1|0|1|170721289|1");
  const Output list = run({"list", "--supi", supi});
  ok(list);
  EXPECT_NE(list.out.find("  session slice=2-0000AB dnn=lab.net type=ipv4 ambr_dl=2000 ambr_ul=3000"
                          " 5qi=7 arp=3 arp_can_preempt=yes arp_preemptable=yes"
                          " up_integrity=required up_ciphering=preferred ipv4=10.45.0.9"
                          " default=yes\n"),
            std::string::npos)
      << list.out;
  ok(run({"set", "--supi", supi, "--slice", "2-0000AB", "--dnn", "LAB.net", "--ipv4", "none",
          "--up-integrity", "config", "--5qi", "8"}));
  EXPECT_EQ(query(columns), "2|171|lab.net|2000|3000|8|3|1|1|NULL|1|NULL|1");
  fails(run({"set", "--supi", supi, "--slice", "2-0000AB", "--dnn", "lab.net"}), 2,
        "nothing to change");
  fails(run({"add", "--supi", supi, "--slice", "3", "--dnn", "a"}), 1,
        "no such subscriber or slice");
  ok(run({"del", "--supi", supi, "--slice", "2-0000AB", "--dnn", "lab.net"}));
  fails(run({"del", "--supi", supi, "--slice", "2-0000AB", "--dnn", "lab.net"}), 1,
        "no such session");
  ok(run({"del", "--supi", supi, "--slice", "2-0000AB"}));
  EXPECT_EQ(query("SELECT count(*) FROM nssai"), "1");
  EXPECT_EQ(query("SELECT count(*) FROM subscriber"), "1");
  ok(run({"del", "--supi", supi}));
  EXPECT_EQ(query("SELECT count(*) FROM subscriber"), "0");
  fails(run({"list", "--supi", supi}), 1, "no such subscriber");
  const Output empty = run({"list"});
  ok(empty);
  EXPECT_EQ(empty.out, "");
}

// ---- Wrong command lines ----

TEST_F(Tool, KeysAreNoArguments) {
  add();
  const std::string k(kK);
  // The outputs must not repeat them; run() checks that.
  fails(run({"add", "--supi", kOtherSupi.imsi, "--k", k}), 2, "argument 8: unknown option");
  fails(run({"add", "--supi", kOtherSupi.imsi, "--k=" + k}), 2, "argument 8: unknown option");
  fails(run({"add", "--supi", kOtherSupi.imsi, k}, kKeys), 2, "unknown command; see --help");
  fails(run({"set", "--supi", kSupi.imsi, "--keys", k}, kKeys), 2, "unknown command; see --help");
  fails(run({"add", "--supi", k}, kKeys), 2, "--supi: expected 6 to 15 digits");
  fails(run({"set", "--supi", kSupi.imsi, "--sqn", k}), 2, "--sqn: expected 0 to 281474976710655");
  fails(run({"set", "--supi", kSupi.imsi, "--algorithm", k}), 2,
        "--algorithm: expected one of milenage, tuak");
  EXPECT_EQ(query("SELECT count(*) FROM subscriber"), "1");
}

TEST_F(Tool, WrongOptions) {
  const std::string supi = kSupi.imsi;
  const auto wrong = [&](std::vector<std::string> arguments, const std::string& message) {
    SCOPED_TRACE(message);
    fails(run(std::move(arguments), kKeys), 2, message);
  };
  wrong({}, "unknown command; see --help");
  wrong({"hnkey"}, "unknown command; see --help");
  wrong({"add"}, "--supi: missing");
  wrong({"add", "--supi"}, "--supi: the value is missing");
  wrong({"add", "--supi", supi, "--supi", supi}, "--supi: given twice");
  wrong({"add", "--supi", supi, "--dnn", "x"}, "--slice: missing");
  wrong({"add", "--supi", supi, "--isim"}, "--isim: not an option of this command");
  wrong({"add", "--supi", supi, "--5qi", "9"}, "--5qi: not an option of this command");
  wrong({"add", "--supi", supi, "--slice", "1", "--sqn", "1"},
        "--sqn: not an option of this command");
  wrong({"set", "--supi", supi, "--slice", "1"}, "--default: missing");
  for (const char* number :
       {"", "-1", "+1", "0x10", "1 ", "281474976710656", "99999999999999999999999"}) {
    wrong({"add", "--supi", supi, "--sqn", number}, "--sqn: expected 0 to 281474976710655");
  }
  for (const char* field : {"7FFF", "0000", "800", "08000", "0x8000", "80G0"}) {
    wrong({"add", "--supi", supi, "--amf-field", field},
          "--amf-field: expected 8000 to FFFF; the first bit is the separation bit");
  }
  for (const char* slice : {"", "256", "1-", "1-1", "1-00000G", "1-0000001", "-000001", "a"}) {
    wrong({"add", "--supi", supi, "--slice", slice},
          "--slice: expected SST or SST-SD, for example 1 or 1-0000AB");
  }
  // TS 23.003 V17.11.0 9.1, 9.1.1 and 9A; 63 characters are 64 octets, one more than allowed.
  const std::string too_long = std::string(31, 'a') + "." + std::string(31, 'b');
  for (const std::string& dnn :
       {std::string(),       std::string(".a"),       std::string("a."),       std::string("a..b"),
        std::string("a b"),  std::string("a\nb"),     std::string("a_b"),      std::string("*"),
        std::string("-a"),   std::string("a-"),       std::string("a.-b"),     std::string("a-.b"),
        std::string("rac1"), std::string("LAC"),      std::string("sgsn.net"), std::string("Rnc.a"),
        std::string("gprs"), std::string("ims.gprs"), std::string("ims.GPRS"), too_long}) {
    wrong({"add", "--supi", supi, "--slice", "1", "--dnn", dnn},
          "--dnn: expected a DNN of TS 23.003 9.1.1: labels of letters, digits and \"-\", at most"
          " 62 characters, not rac..., lac..., sgsn..., rnc... or ....gprs");
  }
  for (const char* address :
       {"", "10.45.0", "10.45.0.256", "::1", "10.45.0.1/16", "0.0.0.0", "255.255.255.255"}) {
    wrong({"add", "--supi", supi, "--slice", "1", "--dnn", "a", "--ipv4", address},
          "--ipv4: expected the IPv4 address of a host, or none");
  }
  for (const char* five_qi : {"1", "4", "11", "65", "81", "x"}) {
    wrong({"add", "--supi", supi, "--slice", "1", "--dnn", "a", "--5qi", five_qi},
          "--5qi: expected one of 5, 6, 7, 8, 9, 10, 69, 70, 79, 80");
  }
  wrong({"hnkey", "add", "--id", "0", "--profile", "a"}, "--id: expected 1 to 255");
  wrong({"hnkey", "add", "--id", "1", "--profile", "c"}, "--profile: expected one of a, b");
  wrong({"hnkey", "add", "--id", "1"}, "--profile: missing");
  wrong({"ims", "set", "--supi", supi, "--msisdn", "+90555"}, "--msisdn: expected 1 to 15 digits");
  wrong({"ims", "set", "--supi", supi, "--msisdn", "90555"}, "--mnc-digits: missing");
  wrong({"ims", "set", "--supi", supi, "--msisdn", "90555", "--mnc-digits", "1"},
        "--mnc-digits: expected 2 to 3");
  // None of them has made a database.
  EXPECT_FALSE(std::filesystem::exists(directory_.files().database));
  EXPECT_EQ(run_plain({"list"}).err, "gstack-subscriber: --db: missing\n");
  EXPECT_EQ(run_plain({"list", "--db", "x"}).err, "gstack-subscriber: --key-file: missing\n");
}

TEST_F(Tool, Help) {
  const Output help = run_plain({"--help"});
  ok(help);
  EXPECT_NE(help.out.find("hnkey import"), std::string::npos);
}

TEST_F(Tool, NamesThatAreDnns) {
  add();
  const std::string longest = std::string(31, 'a') + "." + std::string(30, 'b');
  for (const std::string& dnn : {std::string("a"), std::string("0-9.X"), std::string("prac"),
                                 std::string("gprs.net"), longest}) {
    ok(run({"add", "--supi", kSupi.imsi, "--slice", "1", "--dnn", dnn}));
  }
}

TEST_F(Tool, WrongKeysOnStdin) {
  const auto wrong = [&](const std::string& input, const std::string& message) {
    SCOPED_TRACE(message);
    fails(run({"add", "--supi", kSupi.imsi}, input), 1, message);
    // The keys come first: a mistake leaves no empty database.
    EXPECT_FALSE(std::filesystem::exists(directory_.files().database));
  };
  const std::string k(kK);
  const std::string opc(kOpc);
  wrong("", "K: missing on the standard input");
  wrong(k + "\n", "OPc: missing on the standard input");
  wrong(k + "\n\n" + opc + "\n", "OPc: missing on the standard input");
  wrong("0x" + k + "\n" + opc + "\n", "K: not a hexadecimal number");
  wrong(k + " " + opc + "\n", "K: not a hexadecimal number");
  wrong(k + "0\n" + opc + "\n", "K: the number of digits is odd");
  wrong(k + k + "00\n" + opc + "\n", "K: longer than 32 octets");
  wrong(k + "\n" + opc.substr(2) + "\n", "OPc must have 16 octets");
  wrong(k + k + "\n" + opc + "\n", "K of Milenage must have 16 octets");
  wrong(kKeys + opc + "\n", "more lines on the standard input than keys");
  ok(run({"add", "--supi", kSupi.imsi}, kKeys + " \n\n"));
}

// More than a pipe holds (64 KiB, pipe(7)): the rest is written after the tool has ended.
TEST_F(Tool, InputThatIsNotRead) {
  const std::string much(1'000'000, '0');
  fails(run({"add", "--supi", kSupi.imsi}, much), 1, "K: longer than 32 octets");
  fails(run({"add", "--nonsense"}, much), 2, "argument 6: unknown option");
  add();
  ok(run({"list"}, much));
  fails(run({"set", "--supi", kSupi.imsi, "--keys"}, kKeys + std::string(1'000'000, ' ') + "0"), 1,
        "more lines on the standard input than keys");  // this one is read to the end
}

TEST_F(Tool, TerminalDoesNotShowTheKeys) {
  const Output added = run_in_terminal({"add", "--supi", kSupi.imsi}, kKeys);
  ok(added);
  EXPECT_EQ(added.out, "K (hexadecimal): \r\nOPc (hexadecimal): \r\n");
  EXPECT_EQ(hex(store()->aka_record(kSupi, AuthApp::usim).value().keys.opc.bytes()), kOpc);
}

// The terminal gets its echo back however the prompt ends.
TEST_F(Tool, EchoComesBack) {
  const std::vector<std::string> arguments{"--db",       directory_.files().database,
                                           "--key-file", directory_.files().key_file,
                                           "add",        "--supi",
                                           kSupi.imsi};
  constexpr tcflag_t kFlags = ECHO | ISIG;
  const auto flags = [](int terminal) {
    termios settings{};
    GSTACK_ASSERT(::tcgetattr(terminal, &settings) == 0);
    return settings.c_lflag & kFlags;
  };
  for (const int signal : {0, SIGTERM, SIGHUP, SIGINT, SIGQUIT}) {
    SCOPED_TRACE(signal);
    int master = -1;
    int terminal = -1;  // stays open here, so the settings outlive the tool
    ASSERT_EQ(::openpty(&master, &terminal, nullptr, nullptr, nullptr), 0);
    ASSERT_EQ(flags(terminal), kFlags);
    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
      const rlimit no_core{0, 0};
      ::setrlimit(RLIMIT_CORE, &no_core);
      if (signal != 0) {
        set_signal(signal, SIG_DFL);  // nohup, for one, makes its children ignore SIGHUP
      }
      ::close(master);
      ::setsid();
      ::ioctl(terminal, TIOCSCTTY, 0);
      for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        ::dup2(terminal, fd);
      }
      ::close(terminal);
      exec(arguments);
    }
    std::string out;
    std::array<char, 256> buffer{};
    while (out.find("K (hexadecimal): ") == std::string::npos) {
      const ssize_t count = ::read(master, buffer.data(), buffer.size());
      ASSERT_GT(count, 0);
      out.append(buffer.data(), static_cast<size_t>(count));
    }
    EXPECT_EQ(flags(terminal), 0U);
    if (signal == 0) {
      ASSERT_EQ(::write(master, "\x03\n", 2), 2);  // ^C is a character of the key here
    } else {
      ASSERT_EQ(::kill(child, signal), 0);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    if (signal == 0) {
      EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    } else {
      EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == signal);
    }
    EXPECT_EQ(flags(terminal), kFlags);
    ::close(terminal);
    ::close(master);
  }
}

TEST_F(Tool, OutputThatCannotBeWritten) {
  add();
  const int full = ::open("/dev/full", O_WRONLY | O_CLOEXEC);
  ASSERT_GE(full, 0);
  const Output list = run({"list"}, "", full);
  ::close(full);
  fails(list, 1, "cannot write the output");
}

TEST_F(Tool, FilesMustExistAndFit) {
  fails(run({"list"}), 1, directory_.files().database + ": no such database");
  add();
  StoreFiles files = directory_.files();
  files.key_file = directory_.directory().file("other.key");
  const auto list = [&] {
    return run_plain({"list", "--db", files.database, "--key-file", files.key_file});
  };
  fails(list(), 1, "key file " + files.key_file + ": No such file or directory");
  write_file(files.key_file, Bytes(32, 1), 0644);
  fails(list(), 1, "key file " + files.key_file + ": the mode must be 0600");
  write_file(files.key_file, Bytes(32, 1), 0600);
  fails(list(), 1, files.database + ": the key file does not belong to this database");
  RawDatabase(files.database).run("UPDATE meta SET value = '2' WHERE key = 'schema_version'");
  fails(run({"list"}), 1,
        files.database + ": the database has schema version 2, this program knows only 1");
}

TEST_F(Tool, DatabaseWithoutKeyCheck) {
  add();
  RawDatabase(directory_.files().database).run("DELETE FROM meta WHERE key = 'key_check'");
  fails(run({"list"}), 1,
        directory_.files().database + ": no key check; create the database again");
}

TEST_F(Tool, CreatesTheKeyFile) {
  StoreFiles files{directory_.directory().file("new.db"), directory_.directory().file("new.key")};
  const std::vector<std::string> create{"keyfile", "create", "--key-file", files.key_file};
  const Output created = run_plain(create);
  ok(created);
  EXPECT_EQ(created.out + created.err, "");
  const Bytes key = testing::read_file(files.key_file);
  EXPECT_EQ(key.size(), 32U);
  fails(run_plain(create), 1, "key file " + files.key_file + ": exists already");
  EXPECT_EQ(testing::read_file(files.key_file), key);
  ok(run_plain({"add", "--supi", kSupi.imsi, "--db", files.database, "--key-file", files.key_file},
               kKeys));
  fails(run_plain({"keyfile", "create"}), 2, "--key-file: missing");
  fails(run({"keyfile", "create"}), 2, "--db: not an option of this command");
}

// The core has the database open. A second open_or_create() in its process must not drop the locks
// of the first: the tool would think that nobody uses the database and take the log away. This
// needs a program of its own, a forked child would know the connection of its parent.
TEST_F(Tool, LeavesTheLogOfARunningCore) {
  const auto core = store();
  ASSERT_TRUE(core->add(testing::make_subscriber(), testing::milenage_secrets()));
  store();
  ok(run({"list"}));
  EXPECT_TRUE(std::filesystem::exists(directory_.files().database + "-wal"));
  EXPECT_TRUE(core->write_sqn(kSupi, AuthApp::usim, 0, 1));
  EXPECT_NE(run({"list"}).out.find(" sqn=1 "), std::string::npos);
}

// ---- Home network keys ----

TEST_F(Tool, HomeKeys) {
  const Output a = run({"hnkey", "import", "--id", "1", "--profile", "a"}, kPrivateA);
  ok(a);
  EXPECT_EQ(a.out, std::string("key_id=1 profile=a public_key=") + kPublicA + "\n");
  const Output b =
      run({"hnkey", "import", "--id", "2", "--profile", "b"}, std::string(kPrivateB) + "\n");
  ok(b);
  EXPECT_EQ(b.out, std::string("key_id=2 profile=b public_key=") + kPublicB + "\n");
  const Output made = run({"hnkey", "add", "--id", "200", "--profile", "a"});
  ok(made);
  EXPECT_EQ(made.out.size(), std::string("key_id=200 profile=a public_key=\n").size() + 64);
  const Output list = run({"hnkey", "list"});
  ok(list);
  EXPECT_EQ(list.out, a.out + b.out + made.out);
  fails(run({"hnkey", "add", "--id", "1", "--profile", "b"}), 1, "exists already: home_key.key_id");
  fails(run({"hnkey", "import", "--id", "3", "--profile", "a"}, std::string(kK) + "\n"), 1,
        "private key: must have 32 octets");
  fails(run({"hnkey", "import", "--id", "3", "--profile", "b"}, std::string(64, 'f')), 1,
        "not a private key of secp256r1");
  ok(run({"hnkey", "del", "--id", "1"}));
  fails(run({"hnkey", "del", "--id", "1"}), 1, "no such home network key");
  EXPECT_EQ(run({"hnkey", "list"}).out, b.out + made.out);
}

// ---- IMS ----

TEST_F(Tool, Ims) {
  add();
  add(kOtherSupi);
  const std::string supi = kSupi.imsi;
  const std::string expected =
      "supi=001010000000001 impi=001010000000001@ims.mnc001.mcc001.3gppnetwork.org"
      " home_domain=ims.mnc001.mcc001.3gppnetwork.org auth_app=usim\n"
      "  impu=sip:+905550000001@ims.mnc001.mcc001.3gppnetwork.org default=yes barred=no\n"
      "  impu=tel:+905550000001 default=no barred=no\n"
      "  impu=sip:001010000000001@ims.mnc001.mcc001.3gppnetwork.org default=no barred=yes\n";
  const Output set =
      run({"ims", "set", "--supi", supi, "--msisdn", "905550000001", "--mnc-digits", "2"});
  ok(set);
  EXPECT_EQ(set.out, expected);
  EXPECT_EQ(run({"ims", "list"}).out, expected);
  EXPECT_EQ(run({"ims", "list", "--supi", supi}).out, expected);
  fails(run({"ims", "list", "--supi", kOtherSupi.imsi}), 1, "no such IMS record");
  EXPECT_EQ(query("SELECT supi, sst, dnn, ambr_dl, five_qi, arp FROM session WHERE dnn = 'ims'"),
            "001010000000001|1|ims|4000000|5|1");
  fails(run({"ims", "set", "--supi", kOtherSupi.imsi, "--msisdn", "905550000001", "--mnc-digits",
             "2"}),
        1, "exists already: ims_public_identity.impu");

  // An ISIM with its own keys, and an MNC of three digits
  const Output isim =
      run({"ims", "set", "--supi", supi, "--msisdn", "905550000001", "--mnc-digits", "3", "--isim"},
          std::string(kIsimK) + "\n" + kIsimOpc + "\n");
  ok(isim);
  EXPECT_NE(isim.out.find("home_domain=ims.mnc010.mcc001.3gppnetwork.org auth_app=isim\n"),
            std::string::npos)
      << isim.out;
  const AkaRecord aka = store()->aka_record(kSupi, AuthApp::isim).value();
  EXPECT_EQ(hex(aka.keys.k.bytes()), kIsimK);
  EXPECT_EQ(hex(aka.keys.opc.bytes()), kIsimOpc);

  // The session moves with --slice only.
  ok(run({"add", "--supi", supi, "--slice", "7"}));
  const std::vector<std::string> again{"ims",      "set",          "--supi",       supi,
                                       "--msisdn", "905550000001", "--mnc-digits", "2"};
  std::vector<std::string> moved = again;
  moved.insert(moved.end(), {"--slice", "7"});
  ok(run(moved));
  EXPECT_EQ(query("SELECT sst FROM session WHERE dnn = 'ims'"), "7");
  ok(run(again));
  EXPECT_EQ(query("SELECT sst FROM session WHERE dnn = 'ims'"), "7");

  ok(run({"ims", "del", "--supi", supi}));
  fails(run({"ims", "del", "--supi", supi}), 1, "no such IMS record");
  EXPECT_EQ(query("SELECT dnn FROM session WHERE supi = '" + supi + "'"), "internet");
  EXPECT_EQ(run({"ims", "list"}).out, "");
}

}  // namespace
}  // namespace gstack::core
