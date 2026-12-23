// Compares the element tables with TS 24.501 V17.18.1, clauses 8.2 and 8.3, as extracted from the
// ETSI document by extract_tables.py, and tests the limits of every element that is listed there.

#include <gtest/gtest.h>

#include <charconv>
#include <map>
#include <sstream>

#include "tests/core/nas/support.h"

namespace gstack::core::nas::test {
namespace {

struct Row {
  uint8_t iei = 0;
  std::string name;
  char presence = 0;
  std::string format, length;

  bool imperative() const { return iei == 0; }
  bool half() const { return length == "1/2" || (format == "TV" && length == "1"); }
  size_t length_octets() const {
    return format == "LV" || format == "TLV" ? 1 : format == "LV-E" || format == "TLV-E" ? 2 : 0;
  }
  size_t overhead() const { return length_octets() + (imperative() ? 0 : 1); }
  // Of the value, in octets
  size_t min_value() const { return whole(length.substr(0, length.find('-'))) - overhead(); }
  size_t max_value() const {
    const std::string max = length.substr(length.find('-') + 1);
    const size_t codable = length_octets() == 1 ? 0xFF : 0xFFFF;
    return max == "n" ? codable : std::min(whole(max) - overhead(), codable);
  }

 private:
  static size_t whole(const std::string& number) { return std::stoul(number); }
};
struct Table {
  std::string name;
  bool uplink = false, downlink = false;
  uint8_t type = 0;
  std::vector<Row> rows;

  Decoder decoder() const {
    return type < 0x80 ? (uplink ? Decoder::uplink_mm : Decoder::downlink_mm)
                       : (uplink ? Decoder::uplink_sm : Decoder::downlink_sm);
  }
};

uint8_t hex_octet(std::string text) {
  std::replace(text.begin(), text.end(), '-', '0');  // half octet identifiers
  return text.empty() ? uint8_t{0} : from_hex(text).at(0);
}

const std::vector<Table>& standard() {
  static const std::vector<Table> kTables = [] {
    std::vector<Table> tables;
    for (const std::string& line : read_lines("tables_24501.txt")) {
      std::vector<std::string> fields;
      std::istringstream in(line);
      for (std::string field; std::getline(in, field, '|');) {
        fields.push_back(field);
      }
      if (fields.at(0) == "message") {
        const std::string& direction = fields.at(3);
        const bool both = direction == "both";
        tables.push_back({fields.at(2),
                          both || direction.starts_with("UE to"),
                          both || direction.ends_with("to UE"),
                          hex_octet(fields.at(4)),
                          {}});
      } else {
        tables.back().rows.push_back({hex_octet(fields.at(1)), fields.at(2), fields.at(3).at(0),
                                      fields.at(4), fields.at(5)});
      }
    }
    return tables;
  }();
  return kTables;
}

// The tables of the codec by message type
template <class Message, size_t... I>
void collect(std::map<uint8_t, const MessageInfo*>& infos, std::index_sequence<I...>) {
  ((infos[static_cast<uint8_t>(std::variant_alternative_t<I, Message>::kType)] =
        &std::variant_alternative_t<I, Message>::kInfo),
   ...);
}
std::map<uint8_t, const MessageInfo*> codec_tables() {
  std::map<uint8_t, const MessageInfo*> infos;
  const auto add = [&]<class Message>(const Message&) {
    collect<Message>(infos, std::make_index_sequence<std::variant_size_v<Message>>());
  };
  add(UplinkMm{});
  add(DownlinkMm{});
  add(UplinkSm{});
  add(DownlinkSm{});
  return infos;
}

std::string text_of(Format format) {
  switch (format) {
    case Format::half_v:
    case Format::v:
      return "V";
    case Format::lv:
      return "LV";
    case Format::lv_e:
      return "LV-E";
    case Format::half_tv:
    case Format::tv:
      return "TV";
    case Format::tlv:
      return "TLV";
    case Format::tlv_e:
      return "TLV-E";
  }
  return {};
}
std::string text_of(const IeRow& row) {
  if (row.format == Format::half_v) {
    return "1/2";
  }
  const std::string min = std::to_string(row.min);
  return row.max == row.min        ? min
         : row.max == row.kNoLimit ? min + "-n"
                                   : min + "-" + std::to_string(row.max);
}
char text_of(Presence presence) {
  return presence == Presence::mandatory ? 'M' : presence == Presence::conditional ? 'C' : 'O';
}
// Rows for elements that only earlier versions of the message have
bool is_earlier(const IeRow& row) { return row.present == nullptr && row.format != Format::half_v; }

TEST(NasTables, AreThoseOfTheStandard) {
  const std::map<uint8_t, const MessageInfo*> codec = codec_tables();
  EXPECT_EQ(codec.size(), standard().size());
  for (const Table& table : standard()) {
    SCOPED_TRACE(table.name);
    ASSERT_TRUE(codec.contains(table.type));
    const MessageInfo& info = *codec.at(table.type);
    EXPECT_TRUE(std::string(info.name).starts_with(table.name)) << info.name;
    EXPECT_EQ(info.uplink, table.uplink);
    EXPECT_EQ(info.downlink, table.downlink);
    size_t next = 0;
    for (const IeRow& row : info.ies) {
      if (is_earlier(row)) {
        continue;
      }
      ASSERT_LT(next, table.rows.size());
      const Row& expected = table.rows[next++];
      SCOPED_TRACE(expected.name);
      EXPECT_EQ(row.name, expected.name);
      EXPECT_EQ(row.iei, expected.iei);
      EXPECT_EQ(text_of(row.presence), expected.presence);
      EXPECT_EQ(text_of(row.format), expected.format);
      EXPECT_EQ(text_of(row), expected.length);
      EXPECT_EQ(row.format == Format::half_v || row.format == Format::half_tv, expected.half());
    }
    EXPECT_EQ(next, table.rows.size());
  }
}

Bytes repeated(const Bytes& unit, size_t size) {
  Bytes out;
  while (out.size() < size) {
    out.insert(out.end(), unit.begin(), unit.end());
  }
  out.resize(size);
  return out;
}
bool contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

// A syntactically correct value with this size, by the clause of the element
Bytes valid_value(const std::string& name, size_t size) {
  Bytes value(size);
  if (size == 0) {
    return value;
  }
  if (name == "5G-GUTI" || name == "Additional GUTI") {
    value.at(0) = 0xF2;
  } else if (name == "5G-S-TMSI") {
    value.at(0) = 0xF4;
  } else if (name == "IMEISV") {
    value.at(0) = 0x05;
    value.at(size - 1) = 0xF0;
  } else if (contains(name, "obile identity") || name == "non-IMEISV PEI") {
    if (size > 1) {  // SUCI with a network specific identifier: any length
      value = Bytes(size, 'a');
      value.at(0) = 0x11;
    }
  } else if (contains(name, "TAI list") || contains(name, "Forbidden TAI(s)")) {
    value = repeated({0x00, 0x00, 0xF1, 0x10, 0x00, 0x00, 0x01}, size);
  } else if (name == "Rejected NSSAI") {
    value = size == 2 ? Bytes{0x10, 1} : repeated({0x40, 1, 2, 3, 4}, size);
  } else if (name.ends_with(" NSSAI") && !contains(name, "mapped") && !contains(name, "Extended")) {
    value = size == 2 ? Bytes{1, 1} : repeated({8, 1, 2, 3, 4, 5, 6, 7, 8}, size);
  } else if (name == "DNN") {
    for (size_t at = 0; at < size;) {
      const size_t label = std::min<size_t>(size - at - 1, 63);
      value.at(at) = static_cast<uint8_t>(label);
      std::fill_n(value.begin() + static_cast<ptrdiff_t>(at) + 1, label, uint8_t{'a'});
      at += 1 + label;
    }
  } else if (name == "5GMM cause" || name == "5GSM cause") {
    value.at(0) = 95;  // defined, and not what an undefined one becomes
  } else if (name == "PDU address") {
    value.at(0) = size == 5 ? 0x01 : 0x0B;
  } else if (name == "Session AMBR") {
    value = repeated({1, 0, 1}, size);
  } else if (name == "Suggested interface identifier") {
    value.at(0) = 0x02;
  } else if (name == "Extended protocol configuration options") {
    value.at(0) = 0x80;
    for (size_t at = 1; at < size;) {
      size_t unit = std::min<size_t>(size - at, 258);
      unit -= size - at - unit == 1 || size - at - unit == 2 ? 3 : 0;
      value.at(at + 1) = 0x0D;
      value.at(at + 2) = static_cast<uint8_t>(unit - 3);
      at += unit;
    }
  } else if (name == "Maximum number of supported packet filters") {
    value = {0x02, 0x20};
  } else if (name == "5GS network feature support" || name == "5GS registration result") {
    value.at(size - 1) = 1;
  }
  return value;
}
uint32_t valid_half(const std::string& name) {
  // SMS: a payload without a PDU session ID
  return name == "Payload container type" ? 2 : name == "ngKSI" || name == "Service type" ? 0 : 1;
}

void add_element(Bytes& pdu, const Row& row, const Bytes& value) {
  if (!row.imperative()) {
    pdu.push_back(row.half() ? static_cast<uint8_t>(row.iei | valid_half(row.name)) : row.iei);
  }
  if (row.length_octets() == 2) {
    pdu.push_back(static_cast<uint8_t>(value.size() >> 8));
  }
  if (row.length_octets() != 0) {
    pdu.push_back(static_cast<uint8_t>(value.size()));
  }
  pdu.insert(pdu.end(), value.begin(), value.end());
}
// The shortest message, but with this value if the element belongs to the imperative part
Bytes shortest_message(const Table& table, const Row* tested = nullptr, const Bytes& value = {}) {
  Bytes pdu = {0x7E, 0, table.type};
  if (table.type >= 0x80) {
    pdu = {0x2E, 1, 1, table.type};
  }
  bool high = false;
  for (const Row& row : table.rows) {
    if (!row.imperative()) {
      break;
    }
    if (row.half()) {
      const uint32_t half = row.name == "Spare half octet" ? 0 : valid_half(row.name);
      if (high) {
        pdu.back() = static_cast<uint8_t>(pdu.back() | half << 4);
      } else {
        pdu.push_back(static_cast<uint8_t>(half));
      }
      high = !high;
    } else {
      add_element(pdu, row, &row == tested ? value : valid_value(row.name, row.min_value()));
    }
  }
  return pdu;
}
Bytes message_with(const Table& table, const Row& tested, const Bytes& value) {
  Bytes pdu = shortest_message(table, &tested, value);
  if (!tested.imperative()) {
    add_element(pdu, tested, tested.half() ? Bytes{} : value);
  }
  return pdu;
}

// The coding has several forms, or octets that are not kept: spare ones, or more PDU sessions than
// a UE can have.
bool is_normalized(const std::string& name) {
  return contains(name, "data status") || contains(name, "session status") ||
         contains(name, "PDU session reactivation result") || contains(name, "TAI");
}

template <class Check>
void for_each_element(const Check& check) {
  for (const Table& table : standard()) {
    for (const Row& row : table.rows) {
      if (row.name != "Spare half octet") {
        SCOPED_TRACE(table.name + ": " + row.name);
        check(table, row);
      }
    }
  }
}

void expect_accepted(const Table& table, const Row& row, size_t size) {
  SCOPED_TRACE("value of " + std::to_string(size) + " octets");
  const Bytes pdu = message_with(table, row, valid_value(row.name, size));
  const Outcome outcome = decode(table.decoder(), pdu);
  ASSERT_TRUE(outcome.decoded) << static_cast<int>(outcome.error.code) << " " << outcome.error.ie;
  EXPECT_TRUE(outcome.ignored.empty());
  if (is_normalized(row.name)) {
    const Outcome second = decode(table.decoder(), outcome.again);
    EXPECT_TRUE(second.decoded && second.ignored.empty());
    EXPECT_EQ(to_hex(second.again), to_hex(outcome.again));
    EXPECT_GT(outcome.again.size(), pdu.size() - size);
  } else {
    EXPECT_EQ(to_hex(outcome.again), to_hex(pdu));
  }
}

TEST(NasElementLimits, ShortestAndLongestValueAreAccepted) {
  int tested = 0;
  for_each_element([&](const Table& table, const Row& row) {
    if (row.half()) {
      expect_accepted(table, row, 0);
    } else {
      // A DNN of one octet would be a label without a character (TS 23.003 9.1).
      expect_accepted(table, row, row.name == "DNN" ? 2 : row.min_value());
      expect_accepted(table, row, row.max_value());
    }
    ++tested;
  });
  EXPECT_GT(tested, 300);
}

// 7.5.1 for the imperative part, 7.7.2 for conditional and 7.7.1 for optional elements
void expect_refused(const Table& table, const Row& row, const Bytes& pdu) {
  const Outcome outcome = decode(table.decoder(), pdu);
  if (row.presence == 'O') {
    ASSERT_TRUE(outcome.decoded);
    EXPECT_EQ(outcome.ignored,
              (std::vector<IgnoredIe>{{row.iei, IgnoreReason::optional_ie_syntax_error}}));
    // The element is treated as not present.
    EXPECT_EQ(to_hex(outcome.again), to_hex(shortest_message(table)));
  } else {
    ASSERT_FALSE(outcome.decoded);
    EXPECT_EQ(outcome.error.code, row.presence == 'M' ? DecodeErrc::mandatory_ie_error
                                                      : DecodeErrc::conditional_ie_error);
    EXPECT_EQ(outcome.error.ie, row.name);
    EXPECT_EQ(outcome.error.iei, row.iei);
    EXPECT_EQ(outcome.error.message_type, table.type);
  }
}

TEST(NasElementLimits, OneOctetLessIsASyntaxError) {
  for_each_element([](const Table& table, const Row& row) {
    if (row.length_octets() != 0 && row.min_value() > 0) {
      Bytes value = valid_value(row.name, row.min_value());
      value.pop_back();
      expect_refused(table, row, message_with(table, row, value));
    }
  });
}

TEST(NasElementLimits, ElementsCutByTheEndOfTheMessageAreSyntaxErrors) {
  for_each_element([](const Table& table, const Row& row) {
    if (!row.half() && row.max_value() > 0) {
      const size_t size = std::max<size_t>(row.min_value(), 2 * row.length_octets());
      const size_t valid = std::min(size, row.max_value());
      Bytes pdu = message_with(table, row, valid_value(row.name, valid));
      const size_t element = row.overhead() + valid;
      // Everything from the last octet of the value to the one after the identifier. The table
      // element is the last one unless imperative elements follow it.
      if (&row == &table.rows.back() || !row.imperative()) {
        for (size_t cut = 1; cut < element; ++cut) {
          pdu.pop_back();
          expect_refused(table, row, pdu);
        }
      }
    }
  });
}

// TS 24.007 11.4.2: a greater length than possible is no error, what is too much is ignored.
TEST(NasElementLimits, OctetsAfterTheLongestValueAreIgnored) {
  int tested = 0;
  for_each_element([&](const Table& table, const Row& row) {
    const size_t codable = row.length_octets() == 1 ? 0xFF : 0xFFFF;
    if (row.length_octets() == 0 || row.max_value() == codable) {
      return;
    }
    Bytes value = valid_value(row.name, row.max_value());
    const Outcome expected = decode(table.decoder(), message_with(table, row, value));
    value.push_back(0xFF);
    const Outcome outcome = decode(table.decoder(), message_with(table, row, value));
    ASSERT_TRUE(outcome.decoded);
    EXPECT_TRUE(outcome.ignored.empty());
    EXPECT_EQ(to_hex(outcome.again), to_hex(expected.again));
    ++tested;
  });
  EXPECT_GT(tested, 150);
}

// The encoder refuses what the decoder of the other side would not take.
TEST(NasElementLimits, EncoderKeepsTheLimits) {
  const std::map<uint8_t, const MessageInfo*> codec = codec_tables();
  int tested = 0;
  const auto check = [&](const Table& table, const Row& row, auto decoded) {
    ASSERT_TRUE(decoded);
    const auto ies = codec.at(table.type)->ies;
    const auto ie = std::find_if(ies.begin(), ies.end(), [&](const IeRow& candidate) {
      return candidate.name == row.name && candidate.present != nullptr;
    });
    ASSERT_NE(ie, ies.end());
    std::visit(
        [&](auto& message) {
          const auto encodes = [&](size_t size) {
            // -1: the codec knows the structure of the element and cannot make it that long.
            const Bytes value = valid_value(row.name, size);
            if (!ie->decode(&message, value, table.uplink ? Direction::ul : Direction::dl)) {
              return -1;
            }
            Writer writer({});
            if (!ie->encode(&message, writer, table.uplink ? Direction::ul : Direction::dl) ||
                writer.size() != size) {
              return -1;
            }
            const Result<size_t> encoded = encoded_size(message);
            if (!encoded) {
              EXPECT_EQ(encoded.error().code, Errc::invalid_argument);
              EXPECT_EQ(encoded.error().message, row.name);
            }
            return encoded ? 1 : 0;
          };
          if (encodes(row.max_value() + 1) == -1) {
            return;
          }
          EXPECT_EQ(encodes(row.max_value() + 1), 0);
          EXPECT_EQ(encodes(row.max_value()), 1);
          EXPECT_EQ(encodes(row.min_value()), 1);
          if (row.min_value() > 0) {
            EXPECT_NE(encodes(row.min_value() - 1), 1);
          }
          ++tested;
        },
        *decoded.message);
  };
  for_each_element([&](const Table& table, const Row& row) {
    if (row.length_octets() == 0) {
      return;
    }
    const size_t size = row.name == "DNN" ? 2 : row.min_value();
    const Bytes pdu = message_with(table, row, valid_value(row.name, size));
    switch (table.decoder()) {
      case Decoder::uplink_mm:
        return check(table, row, decode_uplink_mm(pdu));
      case Decoder::downlink_mm:
        return check(table, row, decode_downlink_mm(pdu));
      case Decoder::uplink_sm:
        return check(table, row, decode_uplink_sm(pdu));
      case Decoder::downlink_sm:
        return check(table, row, decode_downlink_sm(pdu));
    }
  });
  EXPECT_GT(tested, 100);
}

}  // namespace
}  // namespace gstack::core::nas::test
