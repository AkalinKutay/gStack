#include "common/rt/cpu_list.h"

#include <gtest/gtest.h>

namespace gstack::rt {
namespace {

CpuSet cpus(std::initializer_list<size_t> list) {
  CpuSet set;
  for (const size_t cpu : list) {
    set.set(cpu);
  }
  return set;
}

TEST(CpuList, Formats) {
  EXPECT_EQ(format_cpu_list(CpuSet()), "");
  EXPECT_EQ(format_cpu_list(cpus({4})), "4");
  EXPECT_EQ(format_cpu_list(cpus({0, 1, 2, 3, 4, 5, 6, 7, 10, 11})), "0-7,10-11");
  EXPECT_EQ(format_cpu_list(cpus({0, 2, 4, 63})), "0,2,4,63");
  EXPECT_EQ(format_cpu_list(~CpuSet()), "0-63");
}

TEST(CpuList, Parses) {
  EXPECT_EQ(parse_cpu_list(""), CpuSet());
  EXPECT_EQ(parse_cpu_list("4"), cpus({4}));
  EXPECT_EQ(parse_cpu_list("0-2,5,62-63"), cpus({0, 1, 2, 5, 62, 63}));
  EXPECT_EQ(parse_cpu_list("5,0-2,1"), cpus({0, 1, 2, 5}));
}

TEST(CpuList, RejectsWhatIsNotAList) {
  for (const char* text : {",", "1,", ",1", "1-", "-1", "3-1", "64", "0-64", "a", "1 2", "1-2-3",
                           "99999999999999999999"}) {
    EXPECT_EQ(parse_cpu_list(text), std::nullopt) << text;
  }
}

}  // namespace
}  // namespace gstack::rt
