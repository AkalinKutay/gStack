# With GSTACK_ONLY: ran/ngap;ran/ngap_proc;ran/fakes;common.
# Runs itself inside "unshare -Urn"; needs unprivileged user namespaces and the kernel module sctp.
gstack_add_test(ran_ngap_proc_test DEPS gstack_ran_ngap gstack_ran_fakes REQUIRES SCTP::sctp)
