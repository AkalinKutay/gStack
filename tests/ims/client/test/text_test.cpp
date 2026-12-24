#include "tests/ims/client/text.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gstack::ims_client {
namespace {

using Parts = std::vector<std::string_view>;

TEST(Text, SplitKeepsQuotedAndBracketedSeparators) {
  EXPECT_EQ(split(" a , b ,, c", ','), (Parts{"a", "b", "c"}));
  EXPECT_EQ(split(R"("Doe, \"J\"" <sip:a,b@h>;x="1,2",<sip:c>)", ','),
            (Parts{R"("Doe, \"J\"" <sip:a,b@h>;x="1,2")", "<sip:c>"}));
  EXPECT_EQ(split("", ','), Parts{});
}

TEST(Text, ParamsHaveNamesWithoutCaseAndOptionalValues) {
  const std::vector<Param> params = parse_params(R"(q=0.1; Lr ;alg="a;b" ; port-c = 5100)", ';');
  ASSERT_EQ(params.size(), 4U);
  EXPECT_EQ(*find_param(params, "Q"), "0.1");
  EXPECT_EQ(*find_param(params, "lr"), "");
  EXPECT_EQ(*find_param(params, "alg"), "a;b");
  EXPECT_EQ(*find_param(params, "port-c"), "5100");
  EXPECT_EQ(find_param(params, "port-s"), nullptr);
}

// RFC 4648, 10.
TEST(Text, Base64MatchesTheStandardVectors) {
  constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kVectors{
      {{"", ""},
       {"f", "Zg=="},
       {"fo", "Zm8="},
       {"foo", "Zm9v"},
       {"foob", "Zm9vYg=="},
       {"fooba", "Zm9vYmE="},
       {"foobar", "Zm9vYmFy"}}};
  for (const auto& [plain, encoded] : kVectors) {
    const std::vector<uint8_t> bytes(plain.begin(), plain.end());
    EXPECT_EQ(to_base64(bytes), encoded);
    EXPECT_EQ(from_base64(encoded), bytes);
  }
  EXPECT_FALSE(from_base64("Zm9v!A=="));
  EXPECT_FALSE(from_base64("Zm9vY"));
}

TEST(Text, HexNeedsTheExactLength) {
  std::array<uint8_t, 2> bytes{};
  EXPECT_TRUE(from_hex("0aFF", bytes));
  EXPECT_EQ(bytes, (std::array<uint8_t, 2>{0x0A, 0xFF}));
  EXPECT_EQ(to_hex(bytes), "0aff");
  EXPECT_FALSE(from_hex("0aF", bytes));
  EXPECT_FALSE(from_hex("0aFg", bytes));
}

TEST(Text, NumbersRejectSignsRestsAndOverflow) {
  EXPECT_EQ(parse_number<uint16_t>("65535"), 65535);
  for (const std::string_view bad : {"", "65536", "-1", "+1", "1 ", "1x"}) {
    EXPECT_FALSE(parse_number<uint16_t>(bad)) << bad;
  }
}

}  // namespace
}  // namespace gstack::ims_client
