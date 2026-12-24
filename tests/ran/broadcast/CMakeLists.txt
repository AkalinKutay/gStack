# With GSTACK_ONLY: ran/mac/{ra,harq,pdu,dci,tables};ran/mac/sched/{broadcast,grid,pdcch,pucch};
# ran/broadcast;common/buffer;common/time;common/rt;common/rt_guard
gstack_add_test(ran_broadcast_test DEPS gstack_ran_mac)
