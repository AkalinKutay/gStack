# Runs itself inside "unshare -Urn"; needs unprivileged user namespaces and the kernel module sctp.
gstack_add_test(common_sctp_test DEPS gstack_sctp gstack_common REQUIRES SCTP::sctp)
