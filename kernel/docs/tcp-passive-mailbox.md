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
host loopback. A guest without a pending accept rejects incoming sessions;
there is no queue of pre-accepted sockets in this slice. No service is
started in the normal image.

```sh
cmake -S . -B /tmp/kos-passive -DKOS_TCP_LWIP=ON \
  -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON
cmake --build /tmp/kos-passive --target tcp-passive-mailbox-test
```

The host mailbox tests cover two accepted handles, capacity, foreign-owner
denial, delayed publication and cancellation. The QEMU worker test covers a
real listen/accept/transfer, an accept timeout, owner teardown, rebinding and
cancellation. Still pending: a bounded backlog that can wait for an accept,
process capabilities and Ring 3 bind/listen/accept wrappers, end-to-end testing
with actual processes and guest loopback.
