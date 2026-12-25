gstack_add_test(gnb_front_end_test
  DEPS gstack_gnb_front_end gstack_radio gstack_radio_loopback Threads::Threads
  SOURCES cell_timing_test.cpp front_end_test.cpp radio_monitor_test.cpp radio_rx_test.cpp
          radio_tx_test.cpp)

# SCHED_FIFO threads in virtual time.
gstack_add_test(gnb_front_end_rt_test LABEL rt TIMEOUT 60
  DEPS gstack_gnb_front_end gstack_radio gstack_radio_loopback Threads::Threads
  SOURCES front_end_rt_test.cpp virtual_clock.cpp)
target_link_options(gnb_front_end_rt_test PRIVATE
  LINKER:--wrap=clock_gettime,--wrap=nanosleep,--wrap=syscall
  LINKER:--wrap=pthread_create,--wrap=pthread_join)
if(GSTACK_SANITIZE MATCHES "thread")  # see virtual_clock.h
  set_source_files_properties(virtual_clock.cpp PROPERTIES COMPILE_OPTIONS -fno-sanitize=thread)
endif()
