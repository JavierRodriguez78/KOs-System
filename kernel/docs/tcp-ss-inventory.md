# Read-only TCP diagnostics for ss: first step for #235

A private, opt-in build exposes a bounded snapshot of the real IPv4 test
listener and its accepted streams to the protected `ss` program. It uses
the server fixture from #234. There are no synthetic UDP entries, no
legacy socket registry and no production listener or new networking rights.

The lwIP worker publishes at most four value-only entries under a short
lock. Reads never inspect PCBs. The snapshot reports LISTEN, ESTAB, or
CLOSE-WAIT, numeric local/remote endpoints, and byte counters: RxQ is
the buffered inbound data plus pending echo bytes; TxQ is the lwIP
send buffer currently in use. Closing a session or invalidating the
interface removes its entry. No handle IDs, PIDs, ownership records,
payloads or kernel addresses cross the user ABI.

The syscall obtains the caller UID from the scheduler, not from a
provided argument. Root can inspect all rows, including kernel-owned
diagnostic fixture sockets; other authenticated users see only rows
with their own UID. In this build all live rows are kernel-owned, so
ordinary users see none. The host regression exercises distinct
user-owned rows using fixed values. Actual Ring 3 client and server
rows still need to be registered with their trusted owning UIDs once
the #164/#234 APIs are available outside their test fixtures.

```sh
cmake -S . -B /tmp/kos-tcp-ss -DKOS_TCP_LWIP=ON \
  -DKOS_TCP_SERVER_TEST=ON -DKOS_TCP_SS_TEST=ON
cmake --build /tmp/kos-tcp-ss --target tcp-ss-inventory-test
```

QEMU checks the actual CLI with one static-address vCPU and four DHCP
vCPU: root sees the listener, a live incoming connection, and then its
removal; `ss -l` omits ESTAB; two real unprivileged user accounts cannot
see the same live kernel sockets. Normal builds retain the original
unavailable message and do not implement the private selector.
