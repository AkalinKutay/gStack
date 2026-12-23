# The only part of the PHY that ran and gnb may include and link (platform.md 3.5). Headers only;
# make_l1() of l1.h is defined in gstack_phy.
add_library(gstack_phy_api INTERFACE)
target_link_libraries(gstack_phy_api INTERFACE gstack_common)
