#include "tests/ims/client/isolation.h"

#include <gtest/gtest.h>

namespace gstack::ims_client {
namespace {

bool isolated(const NetworkNamespace& network) {
  return static_cast<bool>(require_isolation(network));
}

// root: process 1 may be read, and only its number counts.
TEST(Isolation, RootNeedsAnotherNamespaceThanProcess1) {
  EXPECT_FALSE(isolated({.own = 7, .machine = 7}));
  EXPECT_FALSE(isolated({.own = 7,
                         .machine = 7,
                         .in_child_user_namespace = true,
                         .owned_by_our_user_namespace = true}));
  EXPECT_FALSE(isolated({.own = {}, .machine = 7}));
  EXPECT_TRUE(isolated({.own = 8, .machine = 7}));
}

// "unshare -Urn" has both; "unshare -Ur" alone stays in the machine's network, and a process with
// CAP_NET_ADMIN but without a namespace is there too.
TEST(Isolation, OthersNeedANamespaceOfTheirOwnUserNamespace) {
  EXPECT_TRUE(isolated({.own = 8,
                        .machine = {},
                        .in_child_user_namespace = true,
                        .owned_by_our_user_namespace = true}));
  EXPECT_FALSE(isolated({.own = 7, .machine = {}, .in_child_user_namespace = true}));
  EXPECT_FALSE(isolated({.own = 7, .machine = {}, .owned_by_our_user_namespace = true}));
  EXPECT_FALSE(isolated({}));
}

TEST(Isolation, ReadsTheOwnNamespace) { EXPECT_TRUE(read_network_namespace().own); }

}  // namespace
}  // namespace gstack::ims_client
