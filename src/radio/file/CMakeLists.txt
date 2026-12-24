# The metadata of a recording is JSON, which yaml-cpp reads.
if(TARGET yaml-cpp::yaml-cpp)
  gstack_add_module(gstack_radio_file DEPS gstack_radio_api REQUIRES yaml-cpp::yaml-cpp)
endif()
