# 5GSM state machine and user plane of the PDU sessions (core-network.md 1.3, 2.3, 2.6, 7.4).
# REQUIRES: GSTACK_LOG needs it, and cross builds have none.
gstack_add_module(gstack_core_smf DEPS gstack_core_api gstack_core_nas REQUIRES fmt::fmt)
