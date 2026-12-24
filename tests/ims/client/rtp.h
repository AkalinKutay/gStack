#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/event_loop.h"
#include "tests/ims/client/media.h"
#include "tests/ims/client/sockets.h"
#include "tests/ims/client/timers.h"

namespace gstack::ims_client {

struct RtpHeader {
  bool marker = false;
  uint8_t payload_type = 0;
  uint16_t sequence = 0;
  uint32_t timestamp = 0;
  uint32_t ssrc = 0;
};
void write_rtp_header(const RtpHeader& header, std::vector<uint8_t>& out);
// The header and the payload; nothing if this is not RTP version 2.
std::optional<std::pair<RtpHeader, std::span<const uint8_t>>> parse_rtp(
    std::span<const uint8_t> packet);

// RTCP of one participant (RFC 3550, 6.4 and 6.5).
struct SenderInfo {
  uint64_t ntp_time = 0;  // seconds since 1900 in the upper half
  uint32_t rtp_time = 0;  // the same moment
  uint32_t packets = 0;
  uint32_t octets = 0;
};
struct ReceptionReport {
  uint32_t ssrc = 0;
  uint8_t fraction_lost = 0;  // of 256, since the last report
  uint32_t lost = 0;
  uint32_t highest_sequence = 0;  // with the number of wraps in the upper half
  uint32_t jitter = 0;            // in timestamp units
  uint32_t last_sr = 0;           // middle 32 bits of the last SR's NTP time, 0: none
  uint32_t delay_since_sr = 0;    // in 1/65536 s
};
uint64_t ntp_time(std::chrono::nanoseconds since_1970) noexcept;
// SR or RR with at most one report, then SDES with the CNAME.
std::vector<uint8_t> build_rtcp(uint32_t ssrc, const std::optional<SenderInfo>& sender,
                                const std::optional<ReceptionReport>& report,
                                std::string_view cname);
struct RtcpInfo {
  std::optional<uint32_t> sr_time;  // what a report about this SR has to repeat in last_sr
};
// Nothing if the packet does not begin with an SR or RR.
std::optional<RtcpInfo> parse_rtcp(std::span<const uint8_t> packet) noexcept;

// Statistics over the received packets of one side (RFC 3550, 6.4.1 and A.1, A.3, A.8).
class RtpStatistics {
 public:
  using Time = std::chrono::nanoseconds;  // CLOCK_MONOTONIC, the same in every process

  explicit RtpStatistics(Time start) noexcept : last_arrival_(start) {}

  // From here on only these payload types count.
  void accept(uint8_t speech_type, std::optional<uint8_t> event_type) noexcept;
  void on_packet(std::span<const uint8_t> packet, uint32_t clock_hz, Time arrival);
  // A pause that both sides agreed on does not count as a gap.
  void interrupt() noexcept { gap_open_ = false; }
  void fill(MediaReport& report, Time now) const noexcept;

  // About the current source, without the times of its SR. Starts the next interval of
  // fraction_lost.
  std::optional<ReceptionReport> take_report() noexcept;

 private:
  static constexpr size_t kWindow = 1024;  // packets in which a repetition is recognised

  int64_t expected_here() const noexcept { return highest_ - first_ + 1; }
  int64_t lost_here() const noexcept;
  void restart(const RtpHeader& header);

  std::optional<uint8_t> speech_type_;
  std::optional<uint8_t> event_type_;
  int64_t wrong_type_ = 0;

  bool any_ = false;
  uint32_t ssrc_ = 0;
  int64_t first_ = 0;  // extended sequence numbers
  int64_t highest_ = 0;
  int64_t received_here_ = 0;
  int64_t lost_before_ = 0;        // of earlier sources
  int64_t expected_reported_ = 0;  // when the last report was made
  int64_t received_reported_ = 0;
  std::array<int64_t, kWindow> seen_{};

  int64_t received_ = 0;
  int64_t reordered_ = 0;
  int64_t duplicates_ = 0;

  bool transit_known_ = false;
  double transit_ = 0;
  double jitter_ = 0;
  double clock_hz_ = 1;

  bool gap_open_ = false;
  Time last_arrival_;
  Time max_gap_{0};

  int64_t delay_samples_ = 0;
  Time delay_min_{0};
  Time delay_max_{0};
  Time delay_sum_{0};
};

// One packet of a codec whose speech bits carry the time of sending, for RtpStatistics.
std::vector<uint8_t> speech_payload(const CodecProfile& codec, RtpStatistics::Time now);

// Sends 20 ms packets at a constant rate and measures what arrives.
class RtpSession final : public Media {
 public:
  // Takes the first free pair of ports from first_port on.
  static Result<std::unique_ptr<Media>> open(EventLoop& loop, const LocalAddress& local,
                                             uint16_t first_port);
  ~RtpSession() override;

  uint16_t port() const override { return port_; }
  void start(const MediaPath& path) override;
  MediaReport report() const override;

 private:
  RtpSession(EventLoop& loop, std::string address, uint16_t port, FileDescriptor rtp,
             FileDescriptor rtcp);

  // The RTP clock runs on while nothing is sent (RFC 3550, 5.1).
  uint32_t timestamp_at(TimerQueue::Clock::time_point time) const noexcept;
  void send_packet();
  void send_rtcp();
  void read_rtp();
  void read_rtcp();

  EventLoop& loop_;
  std::string address_;
  uint16_t port_;
  FileDescriptor rtp_;
  FileDescriptor rtcp_;
  std::optional<MediaPath> path_;

  RtpHeader next_;  // of the packet at due_
  uint32_t octets_ = 0;
  TimerQueue::Clock::time_point due_;
  Timer pace_;
  Timer rtcp_timer_;
  int64_t sent_ = 0;
  int64_t sent_at_last_report_ = 0;
  int64_t rtcp_sent_ = 0;
  int64_t rtcp_received_ = 0;
  uint32_t last_sr_ = 0;  // middle 32 bits of its NTP time
  RtpStatistics::Time last_sr_arrival_{0};
  RtpStatistics statistics_;
};

}  // namespace gstack::ims_client
