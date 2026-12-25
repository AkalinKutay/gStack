#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include "tests/ran/ngap_proc/wire.h"

namespace gstack::ran::ngap::test {

inline constexpr const char* kAmfAddress = "127.0.0.1";
inline constexpr const char* kGnbAddress = "127.0.0.2";
inline constexpr uint16_t kPort = 38412;
inline constexpr uint32_t kPpid = 60;  // TS 38.412 V17.1.0 7

// The far end of N2: a plain socket of the kernel, without the code under test. One association at
// a time.
class Amf {
 public:
  struct Message {
    uint16_t stream;
    uint32_t ppid;
    Octets octets;
  };

  Amf() = default;
  Amf(const Amf&) = delete;
  Amf& operator=(const Amf&) = delete;
  ~Amf();

  void listen(uint16_t streams = 33);
  void stop_listening();
  // Accepts an association if none is there and reads what has arrived.
  void poll();
  void stop_reading() noexcept { reading_ = false; }

  void send(uint16_t stream, const Pdu& pdu) { send(stream, kPpid, build(pdu)); }
  void send(uint16_t stream, uint32_t ppid, const Octets& octets);
  void shut_down();  // the association
  void abort();
  // Loses the association without a word to the gNB and sets it up again from this side with an
  // INIT, as an AMF that has restarted (TS 38.412 V17.1.0 7).
  void restart();

  bool connected() const noexcept { return fd_ >= 0; }
  std::deque<Message> received;
  size_t accepted = 0;  // associations so far

 private:
  int listener_ = -1, fd_ = -1;
  uint16_t gnb_port_ = 0;
  bool reading_ = true;
};

}  // namespace gstack::ran::ngap::test
