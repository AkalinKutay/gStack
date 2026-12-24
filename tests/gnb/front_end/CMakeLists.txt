gstack_add_test(gnb_front_end_test
  DEPS gstack_gnb_front_end gstack_radio gstack_radio_loopback Threads::Threads
  SOURCES cell_timing_test.cpp front_end_test.cpp radio_monitor_test.cpp radio_rx_test.cpp
          radio_tx_test.cpp)

# SCHED_FIFO threads against the clock of the machine.
gstack_add_test(gnb_front_end_rt_test LABEL rt TIMEOUT 60
  DEPS gstack_gnb_front_end gstack_radio gstack_radio_loopback Threads::Threads
  SOURCES front_end_rt_test.cpp)
