# Authorized TCP listening in the normal image (#615)

The web server (epic #613) needs to accept TCP connections in the normal
image. Until #615 only private fixture images could listen, and only on
one fixed endpoint. This page describes the listener the normal image now
has, who may use it and how it is tested.

Nothing listens at boot. A listener exists only while the verified
`/bin/webserver.uelf` runs and asks for one. It goes away when the program
closes it, exits or is stopped (Ctrl+C, `kill`).

## The role

- **TcpWebServer** (`UserProcessContext::TcpWebServer`) is a kernel
  grant. The launcher gives it only to the verified system image of the
  `webserver` manifest entry: capability `TcpServer`, image `Webserver`,
  built where the portcheck profile is (`PortcheckEnabled`). A user's own
  ELF, a homonym outside /bin and an altered image never get it.
- Any logged-in user may run `webserver`. For each listen request the
  kernel then checks the address, the port and the caller's UID
  (`tcp_server::AuthorizeListen` in `net/tcp_server_policy.hpp`):

| Request | Who |
| --- | --- |
| `127.0.0.1`, ports 1024–65535 | any user |
| the interface's current IPv4 (LAN) | root |
| `0.0.0.0` (loopback and LAN) | root |
| ports 80 and 443 | root; no other port below 1024 |

- The grant lasts for the process only. Stopping the process revokes it:
  the kernel releases its listener, queued connections and streams.
- Other roles of the normal image (the browser, ipinfo, Portcheck) still
  cannot listen or accept. A process without a role gets `E_ACCESS`.

## ABI

The server uses the provisional TCP selectors of `<kos/user_tcp.h>`, in its
own mailbox:

- `LISTEN_IPV4` (89): EBX = port, ECX = IPv4 address in host order
  (`127.0.0.1`, the interface's address or `0`), EDX = 0. A positive result
  is a pending handle: poll it for the bind result. `E_EXISTS` means the
  address and port already listen. `E_AGAIN` means the last listener is still
  being torn down, so retry. `E_UNAVAILABLE` means no usable address (or no
  seeded entropy). `E_ACCESS` means the request is not authorized (see the
  table).
- `ACCEPT` (90): EBX = listener, ECX = deadline (100–5000 ms). Poll returns
  the new stream's handle or `E_TIMEOUT`.
- `CONNECT_IPV4` (82): only `127.0.0.1` and the port of the role's own live
  listener, as a health check.
- `READ`, `WRITE`, `POLL`, `CLOSE`, `CANCEL` as for the other roles.

The engine reaches these calls through its socket adapter
`kernel/user/webserver/platform/ws_kos_net.c` (`ws_net_ops`). The adapter
gets the calls through a function table, so the host test drives it against
a fake kernel.

## Kernel

- **Own mailbox.** `BasicUserTcpMailbox<4>` has four stream slots (accepted
  streams and loopback clients) and one listener slot. So the server never
  takes the browser's or Portcheck's two slots, and they never take its.
  Handles belong to their process. Another process, even with the same UID,
  gets `E_HANDLE`.
- **Backlog.** At most four established connections (as many as the stream
  slots) wait for ACCEPT, for up to 3 s each. More are reset. lwIP completes
  every handshake that arrives in one worker round before the server can
  take any, so a burst of clients must fit here (#618; with two, the third
  of three clients arriving together was reset). lwIP's receive window
  bounds the early data of a waiting connection.
- **Peers.** A LAN or all listener accepts only hosts on the interface's own
  subnet, gateway included (a hypervisor forward or a LAN client). It never
  accepts routed Internet addresses, broadcast or the network address. A
  loopback listener sees loopback peers only. The worker filters every
  packet on the physical interface (`ServerPacket`). A SYN reaches lwIP only
  while a LAN/all listener is open, and later segments only when they match
  a live connection. Nothing in the router is changed and nothing is
  published.
- **Sequence numbers.** The normal image takes TCP initial sequence numbers
  from the seeded entropy source. lwIP asks for them inside
  `tcp_listen_input`, where nothing can be collected. So while a server
  listener is open, the worker keeps eight seeded words ready. It delivers a
  SYN only while one is ready, and polls the loop interface only while all
  eight are. Without seeded entropy, LISTEN fails with `E_UNAVAILABLE`.
- **Loopback.** lwIP's loop interface is built into the normal image.
  Changing the physical interface does not reset it: a loopback listener and
  its connections stay. A LAN listener on the old address is closed
  (`E_IO`), and its connections are dropped without a reset from the
  reassigned address.
- **Restart.** The listener sets `SOF_REUSEADDR` (lwIP `SO_REUSE`). A
  restart therefore binds again while connections it closed first wait in
  TIME_WAIT. A second listener on the same address and port is still
  refused.
- **Resources.** Four more TCP PCBs and pbufs (10 PCBs, 32 segments, a
  48 KiB heap and 16 pool pbufs in the normal image). The server mailbox and
  its stream buffers take about 20 KiB of static memory.

## The reference server

`webserver listen` and `selftest` test this listener. `webserver serve`
is the read-only HTTP service built on it ([webserver-static](webserver-static.md),
#617); #618 and #622 continue it:

    webserver listen [loopback|lan|all] [PORT] [COUNT]
    webserver selftest [PORT]

`listen` answers COUNT connections (1–4, default 2; all may be open at
once) with one line each, `KOS-WS <n> <their line>`. It then closes the
listener and exits. lan and all print a warning that the port is reachable
from the local network. `selftest` checks, on loopback: a busy port, a
refused address, two exchanges with end of stream, an accept revoked by
closing the listener, and a rebind.

## Tests

- `tools/tests/tcp_server_policy_test.cpp`: listen authorization, peers,
  packet filter, the role's operations and the server mailbox (slots,
  ownership, exit).
- `kernel/tests/webserver/test_ws_kos_net.c`: the socket adapter against a
  fake kernel (also in `webserver_tests`).
- `tools/webserver_listen_qemu_test.py` (target `webserver-listen-test`,
  normal image, 1 and 4 vCPU). It runs on an isolated e1000 link (QEMU user
  network with `restrict=on` and one host forward) and checks:
  - nothing listens at boot;
  - an ungranted process cannot listen;
  - the loopback self-test passes;
  - two concurrent host clients are answered and closed with FIN, and then
    the port is free;
  - Ctrl+C with a client connected releases the connection and the port, and
    the next listener binds at once;
  - a standard user is refused LAN, all and port 80, and may use loopback.
- `tools/portcheck_qemu_test.py` still passes (Portcheck and the
  `tcp-abi-disabled` probe, which now expects `E_ACCESS` for LISTEN and
  ACCEPT without the role).
