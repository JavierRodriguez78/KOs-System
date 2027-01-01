# TCP passive mailbox: worker pilot (#234)

The passive broker adds one listener slot alongside the two stream slots used
by the TCP worker. A worker only allocates an accepted stream in response to
a live accept ticket. The new handle stays reserved until the owning process
successfully acknowledges the copied accept result. Cancelling an unread
result revokes its reserved stream; a successfully delivered stream is
independent of the listener. Process teardown revokes both kinds and the
worker performs PCB cleanup before reusing a slot.

The pilot is off by default. It introduces no new syscalls and uses synthetic
process-instance owners. The only reachable peer in the pilot is the local
QEMU gateway, on guest TCP port 19010. The reference client binds only to
host loopback. At most one established connection may wait for accept.
A full queue rejects the new connection; a queued connection expires after
three seconds or is discarded on listener close, owner exit or link change.
Queued data remains bounded by the existing lwIP receive window, without an
extra application receive buffer or a published user handle. On accept,
the worker transfers that connection to one of the two stream slots and
lwIP retries delivery of the retained bytes. No service is started in the
normal image.

```sh
cmake -S . -B /tmp/kos-passive -DKOS_TCP_LWIP=ON \
  -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON
cmake --build /tmp/kos-passive --target tcp-passive-mailbox-test
```

The host mailbox tests cover two accepted handles, capacity, foreign-owner
denial, delayed publication and cancellation. The QEMU worker test covers a
real listen/accept/transfer, an accept timeout, queue expiry/overflow,
delivery of data sent before accept, cleanup of an active stream and a queued
connection on owner exit, rebinding and cancellation. This kernel-only
profile is separate from the Ring 3 process probe below.

## Private Ring 3 process probe

A separate fixture grants only the built-in passive probe access to listen
on the existing private guest endpoint. The caller must specify port 19010;
the kernel selects the fixture address and does not start the synthetic listener. Outgoing
connect remains denied in this build. A failed accept result copy to userspace
leaves the child reserved for a retry; process exit reclaims both handles.

The provisional Ring 3 ABI uses LISTEN_IPV4 (89: port/0/0) and ACCEPT
(90: listener/timeout in ms/0). The worker rejects other ports and only a
process with the existing listener grant may call either operation.
The normal image gives these selectors to the web server role only
([tcp-server-listen](tcp-server-listen.md), #615); any other process gets
E_ACCESS without creating a socket.
A second LISTEN returns E_EXISTS while that endpoint is reserved or listening.
E_AGAIN means the worker is still tearing down the cancelled listener; callers
may wait and retry instead of treating it as a new bind. E_UNAVAILABLE indicates
that the interface has no IPv4 address. A positive handle only queues the
request: poll it for the worker's actual bind/listen result.

Run in a Linux network namespace with only loopback active:

    cmake -S . -B /tmp/kos-ring3-passive -DKOS_TCP_LWIP=ON \
      -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON \
      -DKOS_RING3_TCP_TEST=ON -DKOS_RING3_PASSIVE_TEST=ON
    cmake --build /tmp/kos-ring3-passive --target ring3-tcp-passive-test

The test starts three real Ring 3 owners in succession, checks denial without
a capability, and exchanges bytes through a loopback-only e1000 host forward.
The first two owners exit with open handles and the next owner rebinds. The
third explicitly closes the listener before carrying on with the exchange
on its accepted stream. The closed listener handle is invalid; when
`ss` inventory is enabled, the accepted connection remains visible with
the same endpoints and the listener disappears. Explicitly closing the
accepted stream then invalidates its handle and delivers EOF, not a reset.
Before the orderly-close case, a separate probe reuses that port without a
host connection: it checks accept timeout, cancels a second pending accept,
checks that the cancelled handle is invalid, then rebinds and closes before
the process exits. The QEMU harness confirms both unpaired accepts reached
the worker. A production listener API remains out of scope.

### Guest-local loopback (#234)

Configure the same Ring 3 probe in a separate build with
`-DKOS_RING3_LOOPBACK_TEST=ON`, then build `ring3-tcp-loopback-test`.
QEMU starts with no NIC. lwIP supplies a bounded IPv4 loopback interface and
the real Ring 3 app binds to `127.0.0.1:19010`. An in-kernel reference client
exchanges bytes and observes the connection reset after exit; another
Ring 3 process then rebinds and repeats the exchange. This profile starts no
listener by default and does not permit outbound Ring 3 TCP.

### Incoming connections in ss (#235)

Add `-DKOS_TCP_SS_TEST=ON` to the Ring 3 probe configuration and run the
`tcp-incoming-ss-test` target. This read-only view publishes established or
close-wait streams after the owning process has acknowledged the accept
result. Queued and reserved connections do not appear, nor do retired
handles or reused slots with a stale snapshot. As with the outgoing fixture,
ordinary users see only their own rows and root can see all live rows.
The same view displays the actual Ring 3 listen PCB as a `LISTEN` row once
the successful listen result has been acknowledged. The row has a local
endpoint only and disappears on cancellation, owner exit or interface
change; `ss -tl` selects listeners. This does not enable a production socket
API.

### End-to-end Ring 3 loopback

Add both KOS_RING3_LOOPBACK_TEST=ON and KOS_RING3_LOOPBACK_PAIR_TEST=ON
to the private Ring 3 build above and run ring3-tcp-loopback-pair-test.
There is no NIC and no synthetic kernel peer in this profile. One protected
process listens on 127.0.0.1:19010; another connects to that exact endpoint
after receiving its separate, explicit grant. Both own distinct handles,
exchange bytes, and reject each other's read, poll and cancel operations.
The harness checks denial for ungranted processes and runs two successive
pairs to verify that exit releases the port. No service is started by
default and no production or external network access is enabled.

### Explicit connect request (#164)

In the two-process image, the client uses provisional syscall
`KOS_SC_TCP_CONNECT_IPV4` (82) with the Ring 3 ABI version. The three
arguments are IPv4 in dotted-octet order (EBX), port (ECX, 1–65535),
and deadline in milliseconds (EDX, 100–5000). A positive return is
a pending handle; poll for completion using KOS_SC_TCP_POLL.
The trusted launcher must grant the client role. Neither the listener
nor an ungranted process (even one with the same UID) may connect.
Only `127.0.0.1:19010` is authorized; the worker independently checks
the destination. Malformed bounds return `E_ARGUMENT`, a forbidden
endpoint or role returns `E_ACCESS`, and the default image returns
`E_OPERATION`. No DNS, remote destination or listen policy is exposed
by this request.
The same loopback client now uses the provisional READ, WRITE, POLL, CLOSE
and CANCEL selectors (83–87, see <kos/user_tcp.h>). The stream handle is
private to its owning process, including when both peers share a UID.
Read deadlines leave the connection open. POLL does not block; a valid
copy consumes one reply, and partial writes can be retried. CLOSE sends
an orderly FIN; CANCEL revokes the handle and stops the connection.
The client cannot use the old private selectors. The fixture server also
uses READ, WRITE, POLL, CLOSE and CANCEL for owned streams and uses POLL to
collect listener results after LISTEN_IPV4 and ACCEPT. Both peers reject
foreign handles through the same ABI. A listener still cannot connect, a
client cannot listen, and an ungranted process cannot use either role.
The normal image still returns E_OPERATION, and no DNS or external
traffic is enabled by these calls.

## Localhost applications (opt-in)

Build `-DKOS_TCP_LWIP=ON -DKOS_USER_TCP_LOCAL=ON` without any DNS/TCP
fixture options. The normal image still exposes no TCP user selectors.
This profile uses the real mailbox/lwIP worker and public
`<kos/user_tcp.h>` wrappers with separately authorized server and client
roles. It binds only 127.0.0.1:19010 (one listener and two bounded
streams), and denies TCP input/output on the physical interface regardless
of link configuration. Other protocols are not disabled. No listener or
client starts automatically.

Place an isolated ELF32 in the KCC `.uelf` format under the invoking user's home.
The typed wrappers are for the host i386 GCC/Clang SDK; the on-device
KCC compiler integration is not assumed.
From a root foreground protected shell, explicitly grant one role:
```
run-tcp-local-server /home/users/0/server.uelf
run-tcp-local-client /home/users/0/client.uelf
```
An ordinary `run-kcc-user` invocation receives no TCP grant; non-root,
queued/captured and legacy launches cannot grant roles. The application
cannot select a different endpoint, inherit a grant from its argv, or
use the private test selectors. Scope is per process and is revoked on
exit. TLS, general network endpoints, arbitrary ports, and production
listener exposure remain separate work.

Run `ring3-tcp-local-app-test` in an offline namespace. It compiles an
independent ELF and loads it from the guest filesystem, runs ungranted
and non-root denial checks, and executes a real client/server pair in
separate terminals with two successive exchanges and handle isolation.
The four-vCPU test attaches a restricted e1000 and checks its capture
for unexpected TCP frames.

### Private e1000 application server (#234)

Build with `-DKOS_TCP_LWIP=ON -DKOS_USER_TCP_E1000=ON`, mutually exclusive
with the localhost and bundled TCP/DNS fixture images; default OFF. Root may
launch its own protected-home ELF32 with
`run-tcp-private-server /home/users/0/server.uelf`. No listener opens at boot.
Only the server operations are granted (no outbound connect, legacy test
selectors, or arbitrary port). The kernel chooses port 19010 on
10.0.2.77/24 (static) or 10.0.2.15/24 (DHCP), gateway/peer 10.0.2.2;
any other link configuration is rejected. Incoming and outgoing packets retain
the fixed-peer/port filters; this configuration is a lab restriction, not
cryptographic peer authentication. No production or untrusted-network claim.
The same typed stream API in `kos/user_tcp.h` handles listen, accept, read,
write, poll, close and cancellation. The existing bounded worker owns PCBs.
Run `NET_GROUP=e1000-app make net-integration-test` in the offline matrix to
exercise two accepted connections, 8 KiB each way per connection, cancellation,
orderly FIN, abrupt process exit and port reuse with real executables on a disposable disk.
