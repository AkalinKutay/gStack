# Fakes of the interfaces between the modules of src/ran (ran-protocols.md 10), for their tests:
#   FakeL1                     IPhyPort: L1 and the radio, for MAC
#   FakeRlc, FakeRlcSink       IRlcFactory and IRlcEntity for MAC, IRlcSink for RLC
#   FakeRrc                    IRrc and ISrbSink, for NGAP, the SRB PDCP and the ran-cp loop
#   FakeNgap                   INgap and the AMF, for RRC
#   FakeSrbPdcp                ISrbPdcpFactory and ISrbPdcp, for RRC
#   FakeSlot, FakeUp           ran-slot and ran-up at the far end of the rings, for RRC
# With GSTACK_ONLY add ran/fakes;common/buffer;common/time;common/rt_guard to the list.
add_library(gstack_ran_fakes STATIC
  fake_ran.cpp fake_l1.cpp fake_rlc.cpp fake_rrc.cpp fake_ngap.cpp fake_srb_pdcp.cpp fake_slot.cpp
  fake_up.cpp)
target_link_libraries(gstack_ran_fakes PUBLIC gstack_ran_api)
target_include_directories(gstack_ran_fakes PUBLIC ${PROJECT_SOURCE_DIR})

file(GLOB sources CONFIGURE_DEPENDS *_test.cpp)
gstack_add_test(ran_fakes_test DEPS gstack_ran_fakes SOURCES ${sources})
