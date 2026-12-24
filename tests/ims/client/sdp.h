#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"

namespace gstack::ims_client {

// A speech codec at one bit rate, with 20 ms packets.
struct CodecProfile {
  std::string_view name;
  uint32_t clock_hz;
  uint32_t bitrate;
  std::string_view fmtp;
  uint32_t bandwidth_kbps;                // b=AS with IPv4
  uint32_t payload_bytes;                 // RTP payload with its header
  std::array<uint8_t, 2> payload_header;  // the rest of the second byte is already speech for AMR
};
std::span<const CodecProfile> known_codecs() noexcept;
const CodecProfile* find_codec(std::string_view name, uint32_t bitrate) noexcept;

enum class Direction : uint8_t { inactive = 0, sendonly = 1, recvonly = 2, sendrecv = 3 };
std::string_view to_string(Direction direction) noexcept;
bool sends(Direction direction) noexcept;
Direction reversed(Direction direction) noexcept;     // as the other side sees it
Direction common(Direction a, Direction b) noexcept;  // allowed by both

// QoS preconditions with segmented status (RFC 3312), from the view of the SDP's author.
struct Preconditions {
  bool local_ready = false;
  bool remote_ready = false;
  std::string remote_strength = "optional";
  bool confirm_remote = false;  // a=conf:qos remote sendrecv
};

struct PayloadType {
  uint8_t number = 0;
  std::string encoding{};  // "EVS/16000/1"
  std::string fmtp{};
};

struct AudioMedia {
  uint16_t port = 0;
  std::vector<PayloadType> payload_types;     // most preferred first
  uint32_t bandwidth_kbps = 0;                // b=AS, 0: not given
  std::optional<uint32_t> rtcp_sender_bps;    // b=RS
  std::optional<uint32_t> rtcp_receiver_bps;  // b=RR
  uint16_t rtcp_port = 0;                     // port + 1 or a=rtcp (RFC 3605)
  Direction direction = Direction::sendrecv;
  std::optional<Preconditions> preconditions;
};

struct SessionDescription {
  uint64_t session_id = 0;
  uint64_t version = 0;
  std::string address;
  // The m= lines in order. Audio is the first audio line; for the others only what an answer has to
  // repeat is kept.
  struct OtherMedia {
    std::string type;
    uint16_t port = 0;
    std::string protocol;
    std::string formats;
    std::string attributes{};  // lines written below m=, not read
  };
  std::vector<OtherMedia> before_audio;
  AudioMedia audio;
  std::vector<OtherMedia> after_audio;
};

std::string to_string(const SessionDescription& sdp);
Result<SessionDescription> parse_sdp(std::string_view text);  // fails without an audio line

// The first of our codecs that the other side offers or accepts, with the payload type it uses.
struct ChosenCodec {
  const CodecProfile* profile = nullptr;
  PayloadType payload_type;
};
std::optional<ChosenCodec> choose_codec(const AudioMedia& remote,
                                        std::span<const CodecProfile* const> ours);

}  // namespace gstack::ims_client
