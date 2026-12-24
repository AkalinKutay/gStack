# A list of its own because of common/log, which needs fmt. Cross builds have it as headers only.
gstack_add_module(gstack_ran_gtpu DEPS gstack_ran_api gstack_gtpu REQUIRES fmt::fmt)
