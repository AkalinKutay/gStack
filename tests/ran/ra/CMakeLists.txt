# With GSTACK_ONLY: as in tests/ran/broadcast, and ran/ra
file(GLOB sources CONFIGURE_DEPENDS *.cpp)
gstack_add_test(ran_ra_test DEPS gstack_ran_mac
                SOURCES ${sources} ../broadcast/cell.cpp ../grid/test_cell.cpp)
