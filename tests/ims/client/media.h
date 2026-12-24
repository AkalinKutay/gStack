#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "common/result.h"
#include "tests/ims/client/sdp.h"

namespace gstack::ims_client {

struct MediaPath {
  std::string address;  // of the other side
  uint16_t rtp_port = 0;
  uint16_t rtcp_port = 0;
  ChosenCodec codec;
  std::optional<uint8_t> event_type{};  // payload type of telephone-event
  bool send = false;                    // RTP; RTCP goes on while a call is on hold
};

struct MediaReport {
  int64_t sent = 0;
  int64_t received = 0;
  int64_t lost = 0;  // expected - received (RFC 3550, 6.4.1), never negative
  int64_t reordered = 0;
  int64_t duplicates = 0;
  int64_t wrong_type = 0;  // packets with a payload type that was not agreed; not in "received"
  int64_t rtcp_sent = 0;
  int64_t rtcp_received = 0;
  double jitter_ms = 0;  // RFC 3550, A.8
  double max_gap_ms = 0;
  double silence_ms = 0;  // since the last RTP packet; since the start without any
  // One way, if the other side is an ims_client on the same machine; otherwise the count is 0.
  int64_t delay_samples = 0;
  double delay_min_ms = 0;
  double delay_mean_ms = 0;
  double delay_max_ms = 0;
};

// RTP and RTCP of one call. The sockets exist from the first offer on.
class Media {
 public:
  Media() = default;
  Media(const Media&) = delete;
  Media& operator=(const Media&) = delete;
  virtual ~Media() = default;

  virtual uint16_t port() const = 0;              // RTP; RTCP uses the next one
  virtual void start(const MediaPath& path) = 0;  // also changes a running one
  virtual MediaReport report() const = 0;
};

using OpenMedia = std::function<Result<std::unique_ptr<Media>>()>;

}  // namespace gstack::ims_client
