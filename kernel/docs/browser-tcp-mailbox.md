# Ring 3 TCP mailbox (internal groundwork for #164)

The bounded mailbox prepares the boundary between the syscall dispatcher
and the existing lwIP worker. It is not a socket API and is not wired into
the kernel yet. This change does not add syscalls or open the network.

- Two slots; initially at most one socket per process instance.
- One outstanding request per slot; up to 512 copied bytes per operation.
  Partial reads and writes are represented by their completed byte count.
- A kernel-provided process-instance identifier, plus a non-reused handle,
  authorizes submission, result retrieval and cancellation.
- An operation ticket rejects completion or acknowledgment from an earlier
  request. A slot cancelled on exit is not reusable until the worker has
  acknowledged disposal. A failed user-memory copy must leave the result
  available for retry rather than advancing its acknowledgment.
- The integrating code must serialize mailbox access using a short lock.
  The TCP worker is the sole lwIP/PCB owner and must never hold that lock
  while calling lwIP. Cancellation does not undo a write already executed.

The next integration must enforce a capability and an explicit peer policy,
copy through checked user-memory helpers, and test two real Ring 3 processes
against dedicated local QEMU listeners. No raw frames or external endpoints
are required for those tests.

Host regression (ASan/UBSan):
```sh
c++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -no-pie \
  -Ikernel/include tools/tests/user_tcp_mailbox_test.cpp -o /tmp/user-tcp-mailbox-test
/tmp/user-tcp-mailbox-test
```
