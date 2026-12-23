// The Cx and Rx side of the core for the three Kamailio processes, without the core
// (docs/ims.md 6.5, 6.7).
//
//   fake_diameter <config.yaml>
//
// Writes one JSON object per event to standard output (event_log.h) and takes the commands of
// control.h on the Unix socket "control". SIGINT and SIGTERM end it.

#include <csignal>
#include <cstdio>
#include <iostream>
#include <random>

#include "tests/ims/fake_diameter/config.h"
#include "tests/ims/fake_diameter/server.h"

namespace {

using gstack::fake_diameter::EventLog;
using gstack::fake_diameter::ProgramConfig;
using gstack::fake_diameter::Server;

Server* running = nullptr;

void on_signal(int /*signal*/) { running->stop(); }

int serve(const char* path) {
  gstack::Result<ProgramConfig> config = gstack::fake_diameter::load_config(path);
  if (!config) {
    std::cerr << "fake_diameter: " << config.error().message << '\n';
    return 2;
  }
  EventLog log([](std::string_view line) { std::cout << line << std::endl; });
  std::random_device random;
  config.value().server.node.first_identifier = random();
  auto server =
      Server::open(std::move(config.value().server), std::move(config.value().subscribers), log);
  if (!server) {
    std::cerr << "fake_diameter: " << server.error().message << '\n';
    return 1;
  }
  running = server.value().get();
  struct sigaction action {};
  action.sa_handler = on_signal;
  ::sigaction(SIGINT, &action, nullptr);
  ::sigaction(SIGTERM, &action, nullptr);
  const gstack::Result<void> done = server.value()->run();
  if (!done) {
    std::cerr << "fake_diameter: " << done.error().message << '\n';
    return 1;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: fake_diameter <config.yaml>\n";
    return 2;
  }
  return serve(argv[1]);
}
