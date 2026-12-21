# Read-only TCP diagnostics for ss (#235)

## Kernel listener fixture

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
ordinary users see none. The host regression also exercises distinct
user-owned rows using fixed values; the separate Ring 3 fixture below
verifies the same policy with real outgoing connections.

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

## Ring 3 client fixture

The same read-only ABI also works in a separate image with
`KOS_TCP_LWIP=ON`, `KOS_TCP_MAILBOX_TEST=ON`, `KOS_RING3_TCP_TEST=ON`
and `KOS_TCP_SS_TEST=ON`. Run the `tcp-user-ss-inventory-test` target with
QEMU TCG (1 and 4 vCPU) and loopback-only reference peers.

```sh
cmake -S . -B /tmp/kos-tcp-user-ss -DKOS_TCP_LWIP=ON \
  -DKOS_TCP_MAILBOX_TEST=ON -DKOS_RING3_TCP_TEST=ON -DKOS_TCP_SS_TEST=ON
cmake --build /tmp/kos-tcp-user-ss --target tcp-user-ss-inventory-test
```

The worker copies the two real TCP connection states, endpoints and queue
lengths without exposing the PCB, handles, UIDs, or payloads. At read time
it validates the snapshot against the exact live mailbox handle and the UID
recorded by the kernel on open. Closing or invalidating a handle hides a
stale snapshot even before a worker refresh; a recycled slot cannot transfer
visibility. Root may see all live rows; other users only see their own UID.
As in the listener image, this is a fixture, not a production socket service.

The QEMU test starts both probes under separate unprivileged accounts.
A host-side barrier keeps both connections alive while each child renders
`ss` and verifies it sees exactly its own endpoint. After exit, the root
`ss` view must be empty. The outgoing test runs in the offline matrix's
`ring3` group. A separate [incoming Ring 3 profile](tcp-passive-mailbox.md#incoming-connections-in-ss-235)
in the `passive` group covers user-owned listeners and accepted sockets.
These checks do not expose TCP diagnostics in the normal image.
