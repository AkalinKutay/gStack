#include "core/pcf/sdp.h"

#include <algorithm>
#include <charconv>
#include <limits>

namespace gstack::core::pcf {
namespace {

// No SIP message over UDP is longer, so no part of it is either.
constexpr size_t kMaxTextSize = 65535;
// Range of the bandwidth AVPs of Rx, TS 29.214 V17.6.0 5.3.16; sums of rates cannot overflow then.
constexpr uint64_t kMaxRateBps = std::numeric_limits<uint32_t>::max();
// IPv4 (20), UDP (8) and RTP (12 octets)
constexpr uint64_t kHeaderBits = 320;
constexpr std::string_view kDigits = "0123456789";

Error malformed(const char* what) { return {Errc::parse_error, what}; }

// Takes 1*DIGIT from the front; empty without digits or above `max`.
std::optional<uint64_t> take_number(std::string_view& text, uint64_t max) {
  uint64_t value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || value > max) {
    return std::nullopt;
  }
  text.remove_prefix(static_cast<size_t>(end - text.data()));
  return value;
}

std::optional<uint64_t> whole_number(std::string_view text, uint64_t max) {
  const std::optional<uint64_t> value = take_number(text, max);
  return text.empty() ? value : std::nullopt;
}

bool take_prefix(std::string_view& text, std::string_view prefix) {
  if (!text.starts_with(prefix)) {
    return false;
  }
  text.remove_prefix(prefix.size());
  return true;
}

// Header bits per second of a=maxprate: 1*DIGIT ["." 1*DIGIT], rounded up (RFC 3890 6.4, 6.6)
std::optional<uint64_t> header_rate(std::string_view packet_rate) {
  constexpr size_t kPlaces = 9;
  constexpr uint64_t kScale = 1'000'000'000;
  const std::optional<uint64_t> whole = take_number(packet_rate, kMaxRateBps);
  if (!whole) {
    return std::nullopt;
  }
  uint64_t fraction = 0;
  if (!packet_rate.empty()) {
    if (!take_prefix(packet_rate, ".") || packet_rate.empty() ||
        packet_rate.find_first_not_of(kDigits) != std::string_view::npos) {
      return std::nullopt;
    }
    for (size_t i = 0; i < kPlaces; ++i) {
      const char digit = i < packet_rate.size() ? packet_rate[i] : '0';
      fraction = fraction * 10 + static_cast<uint64_t>(digit - '0');
    }
    if (packet_rate.find_first_not_of('0', kPlaces) != std::string_view::npos) {
      ++fraction;
    }
  }
  return kHeaderBits * *whole + (kHeaderBits * fraction + kScale - 1) / kScale;
}

// Value of the lines with one meaning. Lines that contradict each other all count as absent.
template <class T>
class Field {
 public:
  // Empty: the line is malformed and counts as absent as well.
  void take(std::optional<T> value) {
    if (!value) {
      return;
    }
    if (state_ == State::absent) {
      value_ = *value;
      state_ = State::present;
    } else if (value_ != *value) {
      state_ = State::contradicted;
    }
  }
  std::optional<T> get() const {
    return state_ == State::present ? std::optional(value_) : std::nullopt;
  }

 private:
  enum class State : uint8_t { absent, present, contradicted };
  T value_{};
  State state_ = State::absent;
};

struct Lines {
  Field<uint64_t> as_bps, tias_bps, header_bps;
  Field<uint64_t> rs_bps, rr_bps, rtcp_port;
  Field<SdpDirection> direction;
  bool rtcp_mux = false;
};

void parse_bandwidth(std::string_view line, Lines& out) {
  if (take_prefix(line, "AS:")) {
    std::optional<uint64_t> bps = whole_number(line, kMaxRateBps / 1000);
    if (bps) {
      *bps *= 1000;
    }
    out.as_bps.take(bps);
  } else if (take_prefix(line, "TIAS:")) {
    out.tias_bps.take(whole_number(line, kMaxRateBps));
  } else if (take_prefix(line, "RS:")) {
    out.rs_bps.take(whole_number(line, kMaxRateBps));
  } else if (take_prefix(line, "RR:")) {
    out.rr_bps.take(whole_number(line, kMaxRateBps));
  }
}

// An address may follow (RFC 3605 2.1). Port 0 would switch the filter off.
std::optional<uint64_t> parse_rtcp_port(std::string_view line) {
  const std::optional<uint64_t> port = take_number(line, 0xFFFF);
  return port != 0U && (line.empty() || line.front() == ' ') ? port : std::nullopt;
}

void parse_attribute(std::string_view line, Lines& out) {
  if (line == "sendrecv") {
    out.direction.take(SdpDirection::sendrecv);
  } else if (line == "sendonly") {
    out.direction.take(SdpDirection::sendonly);
  } else if (line == "recvonly") {
    out.direction.take(SdpDirection::recvonly);
  } else if (line == "inactive") {
    out.direction.take(SdpDirection::inactive);
  } else if (line == "rtcp-mux") {
    out.rtcp_mux = true;
  } else if (take_prefix(line, "rtcp:")) {
    out.rtcp_port.take(parse_rtcp_port(line));
  } else if (take_prefix(line, "maxprate:")) {
    out.header_bps.take(header_rate(line));
  }
}

// media SP port ["/" integer] SP proto 1*(SP fmt) (RFC 4566 9); only the port is of interest.
std::optional<uint16_t> parse_media_line(std::string_view line) {
  const size_t media_size = line.find(' ');
  if (media_size == 0 || media_size == std::string_view::npos ||
      line.find('\0') != std::string_view::npos) {
    return std::nullopt;
  }
  line.remove_prefix(media_size + 1);
  const std::optional<uint64_t> port = take_number(line, 0xFFFF);
  // Several port pairs would need several rules; phones do not use them.
  if (!port || (take_prefix(line, "/") && take_number(line, 1) != 1U) || line.size() < 2 ||
      line.front() != ' ') {
    return std::nullopt;
  }
  return static_cast<uint16_t>(*port);
}

// ims.md 3.3: b=TIAS counts only together with a=maxprate, and then before b=AS.
std::optional<uint64_t> media_rate(const Lines& lines) {
  const std::optional<uint64_t> tias = lines.tias_bps.get();
  const std::optional<uint64_t> header = lines.header_bps.get();
  return tias && header && *tias + *header <= kMaxRateBps ? *tias + *header : lines.as_bps.get();
}

std::optional<uint32_t> narrow(std::optional<uint64_t> bps) {
  return bps ? std::optional(static_cast<uint32_t>(*bps)) : std::nullopt;
}

}  // namespace

Result<SdpMedia> parse_sdp_media(std::string_view text) {
  if (text.size() > kMaxTextSize) {
    return malformed("SDP: too long");
  }
  // The P-CSCF ends Codec-Data with a zero octet (ims.md 3.3).
  while (text.ends_with('\0')) {
    text.remove_suffix(1);
  }

  SdpMedia media;
  Lines lines;
  bool first = true;
  while (!text.empty()) {
    const size_t size = std::min(text.find('\n'), text.size());
    std::string_view line = text.substr(0, size);
    text.remove_prefix(std::min(size + 1, text.size()));
    while (line.ends_with('\r') || line.ends_with(' ')) {
      line.remove_suffix(1);
    }
    const bool is_media_line = take_prefix(line, "m=");
    if (is_media_line != first) {
      return malformed("SDP: not exactly one m= line at the start");
    }
    if (is_media_line) {
      const std::optional<uint16_t> port = parse_media_line(line);
      if (!port) {
        return malformed("SDP: malformed m= line");
      }
      media.port = *port;
      first = false;
    } else if (take_prefix(line, "b=")) {
      parse_bandwidth(line, lines);
    } else if (take_prefix(line, "a=")) {
      parse_attribute(line, lines);
    }
  }
  if (first) {
    return malformed("SDP: no m= line");
  }

  // RFC 3605 2.1: the next port unless a=rtcp names another one; 65536 becomes 0
  media.rtcp_port = static_cast<uint16_t>(lines.rtcp_port.get().value_or(uint64_t{media.port} + 1));
  media.rtcp_mux = lines.rtcp_mux;
  media.direction = lines.direction.get();
  media.rate_bps = narrow(media_rate(lines));
  media.rs_bps = narrow(lines.rs_bps.get());
  media.rr_bps = narrow(lines.rr_bps.get());
  return media;
}

}  // namespace gstack::core::pcf
