gstack_add_module(gstack_radio_loopback DEPS gstack_radio_api Threads::Threads)
gstack_add_kernels(gstack_radio_loopback kernels_scalar.cpp kernels_avx2.cpp)

# make_fading() of fading.h belongs to a work package of its own; without it links are flat.
file(GLOB fading CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fading/*.cpp)
if(fading)
  target_compile_definitions(gstack_radio_loopback PUBLIC GSTACK_RADIO_FADING=1)
endif()
