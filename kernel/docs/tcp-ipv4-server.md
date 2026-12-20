# IPv4 TCP listener: isolated first step for #234

The normal image still starts no TCP listener. The optional
`KOS_TCP_SERVER_TEST` build adds a test-only echo listener in the existing
lwIP worker. It is mutually exclusive with the other TCP fixtures. It binds
the configured e1000 IPv4 address, not a wildcard, and accepts only QEMU
SLIRP's local gateway address (10.0.2.2) for the fixture port (19010).
The test runner binds its host forward to 127.0.0.1 and disables other SLIRP
traffic. Do not deploy the fixture image on a live network.

- The worker owns both the listener and accepted PCBs. No new system
  calls, Ring 3 handles, external services or applications are introduced.
- One listener, at most two pending handshakes and two accepted sessions.
  Additional accepted connections are rejected; there is no unbounded
  queue. Each session has a 4 KiB input buffer, a 256-byte staging buffer,
  an 8 KiB transfer cap and a 10-second inactivity limit.
- Responses may be sent after peer half-close. The worker drains them
  before initiating a graceful close. Link-generation changes dispose of
  the listening PCB and accepted state before replacing interface details.
- Initial setup tests that a duplicate bind fails and that closing the
  listener frees its port. New connections can reuse freed session slots.

```sh
cmake -S . -B /tmp/kos-tcp-server -DKOS_TCP_LWIP=ON -DKOS_TCP_SERVER_TEST=ON
cmake --build /tmp/kos-tcp-server --target tcp-server-ipv4-test
```

The test exercises inbound connections through e1000, with static IPv4 and
1 vCPU and DHCP and 4 vCPU. It checks byte-for-byte echo, a second live
connection, refusal at capacity, FIN, inactivity timeout and slot reuse. The host loopback
forward is not a guest loopback test. Remaining #234 work: a guest loopback
path, explicit Ring 3 listen/accept capability and owned handles, and
end-to-end cancellation and cleanup on process exit.
