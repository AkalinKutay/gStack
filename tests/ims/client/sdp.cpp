#include "tests/ims/client/sdp.h"

#include <fmt/format.h>

#include <algorithm>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

// b=AS: TS 26.114 V17.9.0, Tables 6.7 (AMR), 6.8 (AMR-WB, bandwidth efficient) and 6.9 (EVS, header
// full). Payload headers: RFC 4867, 4.3 (CMR 15, one frame, Q 1) and TS 26.445, A.2.2.1.2 (CMR
// "no request", ToC of Table A.4). fmtp: TS 26.114, Table A.13.4.
constexpr std::string_view kAmrFmtp = "mode-change-capability=2; max-red=220";
constexpr std::array<CodecProfile, 5> kCodecs{{
    {"EVS", 16000, 24400, "br=5.9-24.4; bw=nb-swb; max-red=220", 42, 63, {0xFF, 0x06}},
    {"EVS", 16000, 13200, "br=5.9-13.2; bw=nb-swb; max-red=220", 30, 35, {0xFF, 0x04}},
    {"AMR-WB", 16000, 23850, kAmrFmtp, 41, 61, {0xF4, 0x40}},
    {"AMR-WB",
     16000,
     12650,
     "mode-set=0,1,2; mode-change-capability=2; max-red=220",
     30,
     33,
     {0xF1, 0x40}},
    {"AMR", 8000, 12200, kAmrFmtp, 29, 32, {0xF3, 0xC0}},
}};

constexpr std::array<std::pair<Direction, std::string_view>, 4> kDirections{
    {{Direction::inactive, "inactive"},
     {Direction::sendonly, "sendonly"},
     {Direction::recvonly, "recvonly"},
     {Direction::sendrecv, "sendrecv"}}};

std::optional<Direction> parse_direction(std::string_view text) noexcept {
  const auto* it =
      std::ranges::find_if(kDirections, [&](const auto& entry) { return entry.second == text; });
  if (it == kDirections.end()) return std::nullopt;
  return it->first;
}

std::string_view reservation(bool ready) noexcept { return ready ? "sendrecv" : "none"; }

void write_audio(std::string& text, const AudioMedia& audio) {
  text += fmt::format("m=audio {} RTP/AVP", audio.port);
  for (const PayloadType& type : audio.payload_types) text += fmt::format(" {}", type.number);
  text += "\r\n";
  if (audio.bandwidth_kbps != 0) text += fmt::format("b=AS:{}\r\n", audio.bandwidth_kbps);
  if (audio.rtcp_sender_bps) text += fmt::format("b=RS:{}\r\n", *audio.rtcp_sender_bps);
  if (audio.rtcp_receiver_bps) text += fmt::format("b=RR:{}\r\n", *audio.rtcp_receiver_bps);
  for (const PayloadType& type : audio.payload_types) {
    text += fmt::format("a=rtpmap:{} {}\r\n", type.number, type.encoding);
    if (!type.fmtp.empty()) text += fmt::format("a=fmtp:{} {}\r\n", type.number, type.fmtp);
  }
  if (audio.rtcp_port != 0 && audio.rtcp_port != audio.port + 1) {
    text += fmt::format("a=rtcp:{}\r\n", audio.rtcp_port);
  }
  text += "a=ptime:20\r\na=maxptime:240\r\n";
  if (audio.preconditions) {
    const Preconditions& qos = *audio.preconditions;
    text += fmt::format(
        "a=curr:qos local {}\r\na=curr:qos remote {}\r\n"
        "a=des:qos mandatory local sendrecv\r\na=des:qos {} remote sendrecv\r\n",
        reservation(qos.local_ready), reservation(qos.remote_ready), qos.remote_strength);
    if (qos.confirm_remote) text += "a=conf:qos remote sendrecv\r\n";
  }
  text += fmt::format("a={}\r\n", to_string(audio.direction));
}

void write_other(std::string& text, const SessionDescription::OtherMedia& media) {
  text += fmt::format("m={} {} {} {}\r\n{}", media.type, media.port, media.protocol, media.formats,
                      media.attributes);
}

// "curr:qos local sendrecv", "des:qos mandatory remote sendrecv", "conf:qos remote sendrecv"
void read_precondition(std::string_view value, std::optional<Preconditions>& out) {
  const std::vector<std::string_view> words = split(value, ' ');
  if (words.size() < 3) return;
  if (!out) out.emplace();
  const std::string_view kind = words[0];
  if (kind == "curr:qos") {
    (words[1] == "local" ? out->local_ready : out->remote_ready) = words[2] == "sendrecv";
  } else if (kind == "des:qos" && words.size() == 4 && words[2] == "remote") {
    out->remote_strength = words[1];
  } else if (kind == "conf:qos" && words[1] == "remote") {
    out->confirm_remote = true;
  }
}

void read_payload_attribute(std::string_view value, AudioMedia& audio) {
  const std::string_view kind = take_until(value, ':');
  const std::optional<uint8_t> number = parse_number<uint8_t>(take_until(value, ' '));
  const auto it = std::ranges::find_if(audio.payload_types, [&](const PayloadType& type) {
    return number && type.number == *number;
  });
  if (it != audio.payload_types.end()) (kind == "rtpmap" ? it->encoding : it->fmtp) = trim(value);
}

void read_audio_line(char type, std::string_view value, AudioMedia& audio) {
  if (type == 'b') {
    const std::string_view kind = take_until(value, ':');
    const std::optional<uint32_t> amount = parse_number<uint32_t>(value);
    if (!amount) return;
    if (kind == "AS") audio.bandwidth_kbps = *amount;
    if (kind == "RS") audio.rtcp_sender_bps = *amount;
    if (kind == "RR") audio.rtcp_receiver_bps = *amount;
  } else if (type == 'a') {
    if (const std::optional<Direction> direction = parse_direction(value)) {
      audio.direction = *direction;
    } else if (value.starts_with("rtpmap:") || value.starts_with("fmtp:")) {
      read_payload_attribute(value, audio);
    } else if (value.starts_with("rtcp:")) {
      value.remove_prefix(5);
      audio.rtcp_port = parse_number<uint16_t>(take_until(value, ' ')).value_or(audio.rtcp_port);
    } else {
      read_precondition(value, audio.preconditions);
    }
  }
}

}  // namespace

std::span<const CodecProfile> known_codecs() noexcept { return kCodecs; }

const CodecProfile* find_codec(std::string_view name, uint32_t bitrate) noexcept {
  const auto* it = std::ranges::find_if(kCodecs, [&](const CodecProfile& codec) {
    return iequals(codec.name, name) && codec.bitrate == bitrate;
  });
  return it == kCodecs.end() ? nullptr : it;
}

std::string_view to_string(Direction direction) noexcept {
  return kDirections[static_cast<size_t>(direction)].second;
}

bool sends(Direction direction) noexcept {
  return direction == Direction::sendonly || direction == Direction::sendrecv;
}

Direction reversed(Direction direction) noexcept {
  if (direction == Direction::sendonly) return Direction::recvonly;
  if (direction == Direction::recvonly) return Direction::sendonly;
  return direction;
}

Direction common(Direction a, Direction b) noexcept {
  return static_cast<Direction>(static_cast<unsigned>(a) & static_cast<unsigned>(b));
}

std::string to_string(const SessionDescription& sdp) {
  std::string text = fmt::format("v=0\r\no=- {} {} IN IP4 {}\r\ns=-\r\nc=IN IP4 {}\r\nt=0 0\r\n",
                                 sdp.session_id, sdp.version, sdp.address, sdp.address);
  for (const auto& media : sdp.before_audio) write_other(text, media);
  write_audio(text, sdp.audio);
  for (const auto& media : sdp.after_audio) write_other(text, media);
  return text;
}

Result<SessionDescription> parse_sdp(std::string_view text) {
  SessionDescription sdp;
  std::string audio_address;
  Direction session_direction = Direction::sendrecv;
  enum class Section { session, audio, other } section = Section::session;
  bool has_audio = false;
  while (!text.empty()) {
    std::string_view line = take_until(text, '\n');
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.empty()) continue;
    if (line.size() < 2 || line[1] != '=') return Error{Errc::parse_error, "bad SDP line"};
    const char type = line[0];
    const std::string_view value = line.substr(2);
    if (type == 'm') {
      const std::vector<std::string_view> words = split(value, ' ');
      if (words.size() < 4) return Error{Errc::parse_error, "bad m= line"};
      const std::optional<uint16_t> port = parse_number<uint16_t>(words[1]);
      if (!port) return Error{Errc::parse_error, "bad port in m= line"};
      if (words[0] == "audio" && !has_audio) {
        has_audio = true;
        section = Section::audio;
        sdp.audio.port = *port;
        sdp.audio.direction = session_direction;
        for (const std::string_view word : std::span(words).subspan(3)) {
          const std::optional<uint8_t> number = parse_number<uint8_t>(word);
          if (!number || *number > 127) return Error{Errc::parse_error, "bad payload type"};
          // A repeated number says nothing new, and its attributes could belong to only one entry.
          std::vector<PayloadType>& types = sdp.audio.payload_types;
          if (std::ranges::find(types, *number, &PayloadType::number) == types.end()) {
            types.push_back({.number = *number});
          }
        }
      } else {
        section = Section::other;
        (has_audio ? sdp.after_audio : sdp.before_audio)
            .push_back(
                {.type = std::string(words[0]),
                 .port = *port,
                 .protocol = std::string(words[2]),
                 .formats = fmt::format("{}", fmt::join(words.begin() + 3, words.end(), " "))});
      }
    } else if (type == 'o') {
      const std::vector<std::string_view> words = split(value, ' ');
      if (words.size() != 6) return Error{Errc::parse_error, "bad o= line"};
      sdp.session_id = parse_number<uint64_t>(words[1]).value_or(0);
      sdp.version = parse_number<uint64_t>(words[2]).value_or(0);
    } else if (type == 'c') {
      const std::vector<std::string_view> words = split(value, ' ');
      if (words.size() != 3 || words[1] != "IP4") {
        return Error{Errc::unsupported, "only IPv4 addresses are supported"};
      }
      if (section == Section::session) sdp.address = words[2];
      if (section == Section::audio) audio_address = words[2];
    } else if (section == Section::session && type == 'a') {
      session_direction = parse_direction(value).value_or(session_direction);
    } else if (section == Section::audio) {
      read_audio_line(type, value, sdp.audio);
    }
  }
  if (!has_audio) return Error{Errc::unsupported, "no audio in SDP"};
  if (!audio_address.empty()) sdp.address = audio_address;
  if (sdp.address.empty()) return Error{Errc::parse_error, "no c= line"};
  if (sdp.audio.rtcp_port == 0 && sdp.audio.port != 0) {
    sdp.audio.rtcp_port = static_cast<uint16_t>(sdp.audio.port + 1);
  }
  return sdp;
}

std::optional<ChosenCodec> choose_codec(const AudioMedia& remote,
                                        std::span<const CodecProfile* const> ours) {
  for (const CodecProfile* codec : ours) {
    const std::string encoding = fmt::format("{}/{}", codec->name, codec->clock_hz);
    for (const PayloadType& type : remote.payload_types) {
      // One channel is the default, so "/1" may be missing. The octet-aligned format is not ours.
      const std::string_view offered = type.encoding;
      const bool same = iequals(offered, encoding) || iequals(offered, encoding + "/1");
      if (same && type.fmtp.find("octet-align=1") == std::string::npos) {
        return ChosenCodec{.profile = codec, .payload_type = type};
      }
    }
  }
  return std::nullopt;
}

}  // namespace gstack::ims_client
