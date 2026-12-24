if(TARGET gstack_radio_file)
  gstack_add_test(radio_file_test DEPS gstack_radio gstack_radio_file Threads::Threads)
endif()
