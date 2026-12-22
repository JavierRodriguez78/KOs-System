# Private Ring 3 TCP client (issue #164)

This optional i386 lab profile is disabled by default. It reuses the bounded lwIP mailbox worker; it is mutually exclusive with the local TCP application, private e1000 server, DNS and other TCP fixtures. It does not expose a listener, raw packets, legacy fixture selectors or general Internet egress.

- Build with `KOS_TCP_LWIP=ON` and `KOS_USER_TCP_CLIENT=ON`.
- An authenticated root foreground shell explicitly invokes `run-tcp-private-client /home/users/0/program.uelf`. The loader requires a marked protected ELF under the user's build directory. The kernel assigns a per-process client grant; ordinary launches do not receive it.
- `kos_tcp_connect_ipv4` accepts only host-order IPv4 10.0.2.100 and ports 19000/19001 on the reference static or DHCP QEMU link (10.0.2.77/24 or 10.0.2.15/24, gateway 10.0.2.2). This is an isolated lab policy, not peer authentication or safe use on an untrusted LAN. Connection completion is asynchronous; use the typed stream operations and deadlines in `kos/user_tcp.h`.
- The worker rechecks the link and destination, rejects unexpected packets and uses existing mailbox ownership and cleanup. No listener is compiled into this profile.

Run `NET_GROUP=client-app JOBS=4 make net-integration-test` in the usual offline integration environment. The host policy test covers invalid links, destinations and malformed packets. The QEMU test builds a real ELF32 probe, starts two protected applications in separate GUI tabs and uses two controlled loopback-only host peers. It checks endpoint rejection, ungranted root and standard-user denial, separate handles, exact bidirectional payloads, a read timeout, normal close and cancellation at 1 and 4 vCPU. The QEMU test must pass before claiming this profile works. Physical/KVM networking and arbitrary Internet destinations remain out of scope.
