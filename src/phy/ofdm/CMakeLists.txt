gstack_add_module(gstack_phy)
file(GLOB kernels CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
list(FILTER kernels INCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
gstack_add_kernels(gstack_phy ${kernels})
# Own directory: cross builds have no FFTW and skip it. They test the kernels and the tables; a
# program that needs OfdmModulator or OfdmDemodulator REQUIRES FFTW3f::fftw3f.
add_subdirectory(fftw)
