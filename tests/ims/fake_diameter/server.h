#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "common/result.h"
#include "tests/ims/fake_diameter/codec.h"
#include "tests/ims/fake_diameter/event_log.h"
#include "tests/ims/fake_diameter/node.h"
#include "tests/ims/fake_diameter/socket.h"

namespace gstack::fake_diameter {

// Runs a Node on a TCP port and, if wanted, a Unix socket for control.h. One thread.
class Server final : private Transport {
 public:
  struct Config {
    Node::Config node;
    std::string listen = "127.0.0.1";
    uint16_t port = 3868;  // 0: any free port
    std::string control;   // path of the Unix socket; empty: none
  };

  static Result<std::unique_ptr<Server>> open(Config config, std::vector<Subscriber> subscribers,
                                              EventLog& log);

  uint16_t port() const { return port_; }
  // Serves until stop().
  Result<void> run();
  // From any thread or a signal handler.
  void stop();

 private:
  struct Connection {
    Fd socket;
    FrameReader reader;
    Bytes unsent;
    bool closing = false;
  };
  struct Client {
    Fd socket;
    std::string received;
  };

  Server(Config config, std::vector<Subscriber> subscribers, EventLog& log, Fd listener, Fd control,
         Fd wakeup, uint16_t port);

  void send(LinkId link, const Bytes& message) override;
  void close(LinkId link) override;

  Result<void> step(std::chrono::milliseconds timeout);
  void accept_connection();
  void receive(LinkId link);
  void flush(LinkId link);
  void lose(LinkId link, const std::string& reason);
  // False: the client is gone.
  bool serve_client(Client& client);

  Node node_;
  Fd listener_;
  Fd control_;
  Fd wakeup_;
  uint16_t port_;
  std::map<LinkId, Connection> connections_;
  std::map<int, Client> clients_;
  LinkId next_link_ = 1;
  std::atomic<bool> stopped_{false};
};

}  // namespace gstack::fake_diameter
