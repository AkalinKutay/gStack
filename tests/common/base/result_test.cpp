#include "common/result.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace gstack {
namespace {

struct NoDefault {
  explicit NoDefault(int v) : value(v) {}
  int value;
};

Result<int> parse_digit(char c) {
  if (c < '0' || c > '9') {
    return Error{Errc::parse_error, "not a digit"};
  }
  return c - '0';
}

Result<void> check(bool ok) {
  if (!ok) {
    return Error{Errc::invalid_state, {}};
  }
  return {};
}

static_assert(!std::is_default_constructible_v<Result<int>>);
static_assert(!std::is_convertible_v<Result<int>, bool>);
static_assert(std::is_nothrow_constructible_v<Result<int>, Error>);
static_assert(std::is_nothrow_move_constructible_v<Result<std::unique_ptr<int>>>);
static_assert(!std::is_copy_constructible_v<Result<std::unique_ptr<int>>>);

// Only a bool is a value of Result<bool>; pointers and numbers would become true.
static_assert(std::is_convertible_v<bool, Result<bool>>);
static_assert(std::is_convertible_v<const bool&, Result<bool>>);
static_assert(std::is_constructible_v<Result<bool>, std::vector<bool>::reference>);
static_assert(std::is_convertible_v<Error, Result<bool>>);
static_assert(!std::is_constructible_v<Result<bool>, const char (&)[5]>);
static_assert(!std::is_constructible_v<Result<bool>, const char*>);
static_assert(!std::is_constructible_v<Result<bool>, std::nullptr_t>);
static_assert(!std::is_constructible_v<Result<bool>, int>);
static_assert(std::is_constructible_v<Result<std::string>, const char (&)[5]>);
static_assert(std::is_convertible_v<short, Result<int>>);

TEST(Result, FalseIsAValue) {
  const Result<bool> r = false;
  ASSERT_TRUE(r);
  EXPECT_FALSE(r.value());
}

TEST(Result, ValueOrError) {
  const Result<int> good = parse_digit('7');
  ASSERT_TRUE(good);
  EXPECT_EQ(good.value(), 7);
  const Result<int> bad = parse_digit('x');
  ASSERT_FALSE(bad);
  EXPECT_EQ(bad.error().code, Errc::parse_error);
  EXPECT_EQ(bad.error().message, "not a digit");
}

TEST(Result, MovesValueOut) {
  Result<std::unique_ptr<int>> r = std::make_unique<int>(3);
  const std::unique_ptr<int> p = std::move(r).value();
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(*p, 3);
  Result<NoDefault> n = NoDefault{4};
  n.value().value = 5;
  EXPECT_EQ(n.value().value, 5);
}

TEST(Result, Void) {
  EXPECT_TRUE(check(true));
  const Result<void> r = check(false);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, Errc::invalid_state);
}

TEST(ResultDeathTest, WrongAccessAborts) {
  Result<int> bad = parse_digit('x');
  EXPECT_DEATH(static_cast<void>(bad.value()), "Result holds a value");
  EXPECT_DEATH(static_cast<void>(parse_digit('1').error()), "Result holds an error");
  EXPECT_DEATH(static_cast<void>(check(true).error()), "Result holds an error");
}

}  // namespace
}  // namespace gstack
