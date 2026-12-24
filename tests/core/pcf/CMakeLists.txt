gstack_add_test(core_pcf_test DEPS gstack_core_pcf gstack_core_fakes)
gstack_add_fuzz(core_pcf_fuzz SOURCES core_pcf_fuzz.cpp support.cpp
                DEPS gstack_core_pcf gstack_core_fakes)
