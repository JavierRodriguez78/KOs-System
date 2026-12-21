# TCP client allocation checks (#158)

This profile adds allocator counters to the existing isolated lwIP client
fixture. It does not change the default build, memory pool sizes or TCP
retry/close timers. QEMU uses a disposable disk and loopback-only reference
peers. To run it disconnected from other networks on Linux:

```sh
unshare --user --map-root-user --net bash -ec '
  ip link set dev lo up
  cmake -S . -B /tmp/kos-tcp-mem -DKOS_TCP_LWIP=ON \
    -DKOS_TCP_LWIP_TEST=ON -DKOS_TCP_MEMORY_TEST=ON
  cmake --build /tmp/kos-tcp-mem --target tcp-lwip-memory-test
'
```

The worker records the live baseline after initializing lwIP. It checks that
repeated connect timeouts and explicit cancellations return to that baseline
before starting the next attempt. After the reference exchanges and normal
FIN, it waits for lwIP to reclaim sockets naturally: FIN_WAIT or TIME_WAIT can
temporarily own resources. The workload also drops one outbound data segment
in the second established stream and requires a retransmission at the same
sequence number and exact byte delivery at the host. The guest has a bounded wait; the test does not
abort healthy connections or shorten protocol timers to obtain a pass.

The serial output lists the baseline, final use, peak and configured capacity
for the lwIP heap in bytes and the PCB, TCP segment, PBUF and packet-buffer
pools in objects. The host checks both bounds and exact return to baseline
on 1 vCPU (static) and 4 vCPU (DHCP). Fixed client and ingress-queue sizes
are reported separately; pool object counts must not be added to byte counts.

This is not a measurement of total system RAM, and does not enable TCP on
the normal image, add process syscalls, or prove that these high-water marks
apply to general Internet workloads. The per-process tests for Ring 3 and
DNS remain separate.

## Reference result

With established-stream loss enabled, both TCG profiles measured the same
peaks: 3,880 of 24,576 bytes of lwIP heap, 2 of 4 TCP PCBs, 3 of 16 TCP
segments, 1 of 8 packet buffers, and 0 of 16 standalone PBUF headers. All measured live counts were zero after cleanup.
The fixed client and ingress queue occupied 4,112 and 12,064 bytes respectively
in the i386 fixture. The uninstrumented TCP regression also passed on both
profiles.
