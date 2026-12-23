#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/fake_diameter/codec.h"
#include "tests/ims/fake_diameter/socket.h"

namespace gstack::fake_diameter {

// The requests of a CSCF: AVPs and their order as Kamailio sends them (docs/ims.md 6.5, 6.7).
class CscfRequests {
 public:
  // host is pcscf.<realm> with kRxApplication, or icscf.<realm> or scscf.<realm> with
  // kCxApplication.
  CscfRequests(std::string host, std::string realm, uint32_t application,
               uint32_t first_identifier = 1);

  Message capabilities_exchange();
  Message device_watchdog();
  Message disconnect_peer(uint32_t cause = 0);

  Message user_authorization(std::string_view private_identity, std::string_view public_identity,
                             uint32_t type = 0);
  // resync is RAND || AUTS after a synchronisation failure.
  Message multimedia_auth(std::string_view private_identity, std::string_view public_identity,
                          std::string_view server_name, ByteView resync = {});
  Message server_assignment(std::string_view private_identity, std::string_view public_identity,
                            std::string_view server_name, uint32_t type,
                            bool user_data_available = false);
  Message location_info(std::string_view public_identity);

  struct MediaComponent {
    uint32_t media_type = 0;  // audio
    std::vector<std::string> flow_descriptions;
    std::vector<std::string> codec_data;  // "uplink\noffer\nm=audio ...\r\n"; the final 0 is added
    uint32_t max_bandwidth_ul = 0;
    uint32_t max_bandwidth_dl = 0;
    uint32_t rs_bandwidth = 0;
    uint32_t rr_bandwidth = 0;
  };
  // A second request with the same Session-Id updates the session.
  Message aa(std::string_view session, std::string_view subscription, std::string_view framed_ip,
             const MediaComponent& media);
  Message session_termination(std::string_view session, uint32_t cause);

  std::string new_session();
  // ASA, RTA or DWA.
  Message answer(const Message& request, uint32_t result_code) const;

 private:
  Message base_request(Command command);
  Message application_request(Command command, std::string_view session);
  AvpList application_id() const;

  std::string host_;
  std::string realm_;
  uint32_t application_;
  uint32_t first_identifier_;
  uint32_t next_identifier_;
  uint32_t next_session_ = 1;
};

// One TCP connection of a CSCF to the Diameter server of the core.
class CscfConnection {
 public:
  Result<void> connect(const std::string& address, uint16_t port);
  Result<void> send(const Message& message);
  Result<void> send(ByteView bytes);
  // The next message; Errc::timeout or, after the server closed the connection, Errc::io_error.
  Result<Message> receive(std::chrono::milliseconds timeout);
  void close();

 private:
  Fd socket_;
  FrameReader reader_;
};

}  // namespace gstack::fake_diameter
