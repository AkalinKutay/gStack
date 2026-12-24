gstack_add_test(ran_mac_tables_test DEPS gstack_ran_mac
                SOURCES tables_test.cpp tbs_test.cpp slot_timing_test.cpp)

# L1 and L2 derive the code of a TB separately and must agree. Without the PHY in the build
# (GSTACK_ONLY) there is nothing to compare; with it, phy/ldpc and phy/crc belong to the list.
if(TARGET gstack_phy)
  gstack_add_test(ran_mac_phy_agreement_test DEPS gstack_ran_mac gstack_phy
                  SOURCES phy_agreement_test.cpp)
endif()
