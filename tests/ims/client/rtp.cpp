#include "tests/ims/client/rtp.h"

#include <arpa/inet.h>
#include <fmt/format.h>
#include <sys/epoll.h>
#include <sys/socket.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::nanoseconds;

constexpr size_t kHeaderSize = 12;
constexpr milliseconds kPacketTime{20};
constexpr milliseconds kRtcpInterval{5000};  // RFC 3550, 6.2: the minimum
constexpr std::array<uint8_t, 4> kStamp{0x69, 0x6D, 0x73, 0x54};
constexpr size_t kStampOffset = 2;  // behind the payload header of every codec
constexpr nanoseconds kMaxDelay = std::chrono::seconds(60);
constexpr uint32_t kNtpEpochOffset_s = 2208988800;  // 1900 to 1970
constexpr uint8_t kSenderReport = 200;
constexpr uint8_t kReceiverReport = 201;
constexpr uint8_t kSourceDescription = 202;
constexpr int64_t kNeverSeen = INT64_MIN;  // no extended sequence number, they start below 2^16

template <class T>
void put(std::vector<uint8_t>& out, T value) {
  for (size_t i = sizeof(T); i-- > 0;) out.push_back(static_cast<uint8_t>(value >> (8 * i) & 0xFF));
}

template <class T>
T get(std::span<const uint8_t> bytes, size_t offset) noexcept {
  uint64_t value = 0;
  for (size_t i = 0; i < sizeof(T); ++i) value = value << 8 | bytes[offset + i];
  return static_cast<T>(value);
}

nanoseconds monotonic_now() noexcept {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return std::chrono::seconds(now.tv_sec) + nanoseconds(now.tv_nsec);
}

double to_ms(nanoseconds time) noexcept {
  return std::chrono::duration<double, std::milli>(time).count();
}

void send_to(int fd, const std::string& address, uint16_t port, std::span<const uint8_t> packet) {
  const sockaddr_in to = socket_address(address, port);
  // Losing a packet is a result that the other side measures.
  sendto(fd, packet.data(), packet.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

}  // namespace

void write_rtp_header(const RtpHeader& header, std::vector<uint8_t>& out) {
  out.push_back(0x80);  // version 2
  out.push_back(static_cast<uint8_t>((header.marker ? 0x80 : 0) | header.payload_type));
  put(out, header.sequence);
  put(out, header.timestamp);
  put(out, header.ssrc);
}

std::optional<std::pair<RtpHeader, std::span<const uint8_t>>> parse_rtp(
    std::span<const uint8_t> packet) {
  if (packet.size() < kHeaderSize || packet[0] >> 6 != 2) return std::nullopt;
  RtpHeader header;
  header.marker = (packet[1] & 0x80) != 0;
  header.payload_type = packet[1] & 0x7F;
  header.sequence = get<uint16_t>(packet, 2);
  header.timestamp = get<uint32_t>(packet, 4);
  header.ssrc = get<uint32_t>(packet, 8);
  size_t offset = kHeaderSize + 4 * size_t{packet[0] & 0x0FU};  // CSRC list
  if ((packet[0] & 0x10) != 0) {                                // header extension
    if (packet.size() < offset + 4) return std::nullopt;
    offset += 4 + 4 * size_t{get<uint16_t>(packet, offset + 2)};
  }
  if (packet.size() < offset) return std::nullopt;
  return std::pair{header, packet.subspan(offset)};
}

std::vector<uint8_t> speech_payload(const CodecProfile& codec, RtpStatistics::Time now) {
  std::vector<uint8_t> payload(codec.payload_header.begin(), codec.payload_header.end());
  payload.insert(payload.end(), kStamp.begin(), kStamp.end());
  put(payload, static_cast<uint64_t>(now.count()));
  payload.resize(codec.payload_bytes);
  return payload;
}

uint64_t ntp_time(nanoseconds since_1970) noexcept {
  const auto whole = std::chrono::floor<std::chrono::seconds>(since_1970);
  const auto rest = static_cast<uint64_t>((since_1970 - whole).count());
  return (static_cast<uint64_t>(whole.count()) + kNtpEpochOffset_s) << 32 |
         (rest << 32) / 1'000'000'000;
}

std::vector<uint8_t> build_rtcp(uint32_t ssrc, const std::optional<SenderInfo>& sender,
                                const std::optional<ReceptionReport>& report,
                                std::string_view cname) {
  std::vector<uint8_t> packet;
  packet.push_back(static_cast<uint8_t>(0x80 | (report ? 1 : 0)));
  packet.push_back(sender ? kSenderReport : kReceiverReport);
  put(packet, static_cast<uint16_t>(1 + (sender ? 5 : 0) + (report ? 6 : 0)));
  put(packet, ssrc);
  if (sender) {
    put(packet, sender->ntp_time);
    put(packet, sender->rtp_time);
    put(packet, sender->packets);
    put(packet, sender->octets);
  }
  if (report) {
    put(packet, report->ssrc);
    put(packet, uint32_t{report->fraction_lost} << 24 | (report->lost & 0xFFFFFF));
    put(packet, report->highest_sequence);
    put(packet, report->jitter);
    put(packet, report->last_sr);
    put(packet, report->delay_since_sr);
  }

  std::vector<uint8_t> description;
  put(description, ssrc);
  description.push_back(1);  // CNAME
  description.push_back(static_cast<uint8_t>(cname.size()));
  description.insert(description.end(), cname.begin(), cname.end());
  description.resize((description.size() / 4 + 1) * 4);  // ends with 1 to 4 zero octets
  packet.push_back(0x81);
  packet.push_back(kSourceDescription);
  put(packet, static_cast<uint16_t>(description.size() / 4));
  packet.insert(packet.end(), description.begin(), description.end());
  return packet;
}

std::optional<RtcpInfo> parse_rtcp(std::span<const uint8_t> packet) noexcept {
  if (packet.size() < 8 || packet[0] >> 6 != 2) return std::nullopt;
  if (packet[1] != kSenderReport && packet[1] != kReceiverReport) return std::nullopt;
  RtcpInfo info;
  if (packet[1] == kSenderReport && packet.size() >= 16) info.sr_time = get<uint32_t>(packet, 10);
  return info;
}

void RtpStatistics::accept(uint8_t speech_type, std::optional<uint8_t> event_type) noexcept {
  speech_type_ = speech_type;
  event_type_ = event_type;
}

void RtpStatistics::restart(const RtpHeader& header) {
  if (any_) lost_before_ += lost_here();
  any_ = true;
  ssrc_ = header.ssrc;
  first_ = highest_ = header.sequence;
  received_here_ = 0;
  expected_reported_ = 0;
  received_reported_ = 0;
  seen_.fill(kNeverSeen);
  transit_known_ = false;
}

void RtpStatistics::on_packet(std::span<const uint8_t> packet, uint32_t clock_hz, Time arrival) {
  const auto parsed = parse_rtp(packet);
  if (!parsed) return;
  const auto& [header, payload] = *parsed;
  const bool event = event_type_ && header.payload_type == *event_type_;
  if (speech_type_ && header.payload_type != *speech_type_ && !event) {
    ++wrong_type_;
    return;
  }
  if (!any_ || header.ssrc != ssrc_) restart(header);

  // Extended sequence number: the one closest to the highest so far.
  const auto step =
      static_cast<int16_t>(header.sequence - static_cast<uint16_t>(highest_ & 0xFFFF));
  const int64_t sequence = highest_ + step;
  int64_t& seen = seen_[static_cast<size_t>(sequence) % kWindow];
  if (seen == sequence) {
    ++duplicates_;
    return;
  }
  seen = sequence;
  ++received_;
  ++received_here_;
  if (sequence < highest_) ++reordered_;
  first_ = std::min(first_, sequence);
  highest_ = std::max(highest_, sequence);

  if (gap_open_) max_gap_ = std::max(max_gap_, arrival - last_arrival_);
  gap_open_ = true;
  last_arrival_ = arrival;

  clock_hz_ = clock_hz;
  const double transit = std::chrono::duration<double>(arrival).count() * clock_hz_ -
                         static_cast<double>(header.timestamp);
  if (transit_known_) {
    // The timestamp wraps after 2^32 units.
    const double difference = std::remainder(transit - transit_, 4294967296.0);
    jitter_ += (std::abs(difference) - jitter_) / 16;
  }
  transit_known_ = true;
  transit_ = transit;

  if (payload.size() >= kStampOffset + kStamp.size() + 8 &&
      std::ranges::equal(payload.subspan(kStampOffset, kStamp.size()), kStamp)) {
    // The network can send any number. Compared before the subtraction, which could overflow.
    const Time sent(get<int64_t>(payload, kStampOffset + kStamp.size()));
    if (sent > arrival || sent < arrival - kMaxDelay) return;
    const Time delay = arrival - sent;
    delay_min_ = delay_samples_ == 0 ? delay : std::min(delay_min_, delay);
    delay_max_ = std::max(delay_max_, delay);
    delay_sum_ += delay;
    ++delay_samples_;
  }
}

int64_t RtpStatistics::lost_here() const noexcept {
  return std::max<int64_t>(0, expected_here() - received_here_);
}

void RtpStatistics::fill(MediaReport& report, Time now) const noexcept {
  report.received = received_;
  report.lost = lost_before_ + (any_ ? lost_here() : 0);
  report.reordered = reordered_;
  report.duplicates = duplicates_;
  report.wrong_type = wrong_type_;
  report.jitter_ms = jitter_ * 1000 / clock_hz_;
  report.max_gap_ms = to_ms(max_gap_);
  report.silence_ms = to_ms(now - last_arrival_);
  report.delay_samples = delay_samples_;
  report.delay_min_ms = to_ms(delay_min_);
  report.delay_max_ms = to_ms(delay_max_);
  report.delay_mean_ms = delay_samples_ != 0 ? to_ms(delay_sum_ / delay_samples_) : 0;
}

std::optional<ReceptionReport> RtpStatistics::take_report() noexcept {
  if (!any_) return std::nullopt;
  // RFC 3550, A.3. A late packet can make the interval's loss negative, which counts as none.
  const int64_t expected = expected_here() - std::exchange(expected_reported_, expected_here());
  const int64_t received = received_here_ - std::exchange(received_reported_, received_here_);
  const int64_t lost = expected - received;
  const bool none = expected <= 0 || lost <= 0;
  return ReceptionReport{.ssrc = ssrc_,
                         .fraction_lost = static_cast<uint8_t>(
                             none ? 0 : std::min<int64_t>(lost * 256 / expected, 255)),
                         .lost = static_cast<uint32_t>(std::min<int64_t>(lost_here(), 0x7FFFFF)),
                         .highest_sequence = static_cast<uint32_t>(highest_ & 0xFFFFFFFF),
                         .jitter = static_cast<uint32_t>(jitter_)};
}

Result<std::unique_ptr<Media>> RtpSession::open(EventLoop& loop, const LocalAddress& local,
                                                uint16_t first_port) {
  for (uint32_t port = first_port; port < 65535; port += 2) {
    const auto rtp_port = static_cast<uint16_t>(port);
    Result<FileDescriptor> rtp = bound_socket(SOCK_DGRAM, local, rtp_port);
    if (!rtp) continue;
    Result<FileDescriptor> rtcp =
        bound_socket(SOCK_DGRAM, local, static_cast<uint16_t>(rtp_port + 1));
    if (!rtcp) continue;
    std::unique_ptr<RtpSession> session(new RtpSession(
        loop, local.address, rtp_port, std::move(rtp).value(), std::move(rtcp).value()));
    RtpSession& s = *session;
    Result<void> added = loop.add(s.rtp_.get(), EPOLLIN, [&s](uint32_t) { s.read_rtp(); });
    if (added) added = loop.add(s.rtcp_.get(), EPOLLIN, [&s](uint32_t) { s.read_rtcp(); });
    if (!added) return added.error();
    return std::unique_ptr<Media>(std::move(session));
  }
  return Error{Errc::no_resource, fmt::format("no free RTP port on {}", local.address)};
}

RtpSession::RtpSession(EventLoop& loop, std::string address, uint16_t port, FileDescriptor rtp,
                       FileDescriptor rtcp)
    : loop_(loop),
      address_(std::move(address)),
      port_(port),
      rtp_(std::move(rtp)),
      rtcp_(std::move(rtcp)),
      pace_(loop.timers()),
      rtcp_timer_(loop.timers()),
      statistics_(monotonic_now()) {
  next_.sequence = static_cast<uint16_t>(random_u32() & 0x7FFF);  // RFC 3550, 5.1: random
  next_.timestamp = random_u32();
  next_.ssrc = random_u32();
}

RtpSession::~RtpSession() {
  loop_.remove(rtp_.get());
  loop_.remove(rtcp_.get());
}

void RtpSession::start(const MediaPath& path) {
  const bool first = !path_.has_value();
  const bool sending = path_ && path_->send;
  const auto now = loop_.timers().now();
  if (first) due_ = now;
  const uint32_t timestamp = timestamp_at(now);
  path_ = path;
  statistics_.interrupt();
  statistics_.accept(path.codec.payload_type.number, path.event_type);
  next_.payload_type = path.codec.payload_type.number;
  if (first) rtcp_timer_.start(kRtcpInterval, [this] { send_rtcp(); });
  if (!path.send) {
    pace_.stop();
  } else if (!sending) {
    next_.marker = true;  // start of a talkspurt (RFC 3551, 4.1)
    if (now > due_) {
      next_.timestamp = timestamp;
      due_ = now;
    }
    pace_.start(due_ - now, [this] { send_packet(); });
  }
}

uint32_t RtpSession::timestamp_at(TimerQueue::Clock::time_point time) const noexcept {
  if (!path_) return next_.timestamp;
  const int64_t units = std::chrono::duration_cast<nanoseconds>(time - due_).count() *
                        path_->codec.profile->clock_hz / 1'000'000'000;
  return next_.timestamp + static_cast<uint32_t>(units);
}

void RtpSession::send_packet() {
  std::vector<uint8_t> packet;
  write_rtp_header(next_, packet);
  const std::vector<uint8_t> payload = speech_payload(*path_->codec.profile, monotonic_now());
  packet.insert(packet.end(), payload.begin(), payload.end());
  send_to(rtp_.get(), path_->address, path_->rtp_port, packet);
  ++sent_;
  octets_ += static_cast<uint32_t>(payload.size());
  ++next_.sequence;
  next_.timestamp +=
      static_cast<uint32_t>(path_->codec.profile->clock_hz * kPacketTime.count() / 1000);
  next_.marker = false;
  // The schedule does not drift, and a late packet does not delay the ones after it.
  due_ += kPacketTime;
  pace_.start(std::max(TimerQueue::Clock::duration{}, due_ - loop_.timers().now()),
              [this] { send_packet(); });
}

void RtpSession::send_rtcp() {
  std::optional<SenderInfo> sender;
  if (sent_ != std::exchange(sent_at_last_report_, sent_)) {  // RFC 3550, 6.4
    // Both times are the timer's, however late it runs.
    const auto due = loop_.timers().now();
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    const nanoseconds late = TimerQueue::Clock::now() - due;
    sender = {
        .ntp_time = ntp_time(std::chrono::seconds(now.tv_sec) + nanoseconds(now.tv_nsec) - late),
        .rtp_time = timestamp_at(due),
        .packets = static_cast<uint32_t>(sent_),
        .octets = octets_};
  }
  std::optional<ReceptionReport> report = statistics_.take_report();
  if (report && last_sr_ != 0) {
    report->last_sr = last_sr_;
    const nanoseconds since = monotonic_now() - last_sr_arrival_;
    report->delay_since_sr = static_cast<uint32_t>(since.count() * 65536 / 1'000'000'000);
  }
  const std::vector<uint8_t> packet =
      build_rtcp(next_.ssrc, sender, report, "ims_client@" + address_);
  send_to(rtcp_.get(), path_->address, path_->rtcp_port, packet);
  ++rtcp_sent_;
  rtcp_timer_.start(kRtcpInterval, [this] { send_rtcp(); });
}

void RtpSession::read_rtp() {
  std::array<uint8_t, 2048> buffer{};
  while (true) {
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    const ssize_t length = recvfrom(rtp_.get(), buffer.data(), buffer.size(), 0,
                                    reinterpret_cast<sockaddr*>(&from), &size);
    if (length < 0) return;
    if (path_ && from.sin_addr.s_addr != inet_addr(path_->address.c_str())) continue;
    const uint32_t clock_hz = path_ ? path_->codec.profile->clock_hz : 16000;
    statistics_.on_packet(std::span(buffer).first(static_cast<size_t>(length)), clock_hz,
                          monotonic_now());
  }
}

void RtpSession::read_rtcp() {
  std::array<uint8_t, 2048> buffer{};
  while (true) {
    const ssize_t length = recv(rtcp_.get(), buffer.data(), buffer.size(), 0);
    if (length < 0) return;
    const std::span<const uint8_t> packet = std::span(buffer).first(static_cast<size_t>(length));
    const std::optional<RtcpInfo> info = parse_rtcp(packet);
    if (!info) continue;
    ++rtcp_received_;
    if (info->sr_time) {
      last_sr_ = *info->sr_time;
      last_sr_arrival_ = monotonic_now();
    }
  }
}

MediaReport RtpSession::report() const {
  MediaReport report;
  report.sent = sent_;
  report.rtcp_sent = rtcp_sent_;
  report.rtcp_received = rtcp_received_;
  statistics_.fill(report, monotonic_now());
  return report;
}

}  // namespace gstack::ims_client
