# Networking in KOS

> **PROTECTED mode (default):** [use the Ring 3 applets](ring3-app-migration.md#probar-traceroute).
> The isolated traceroute accepts IPv4 or DNS A and opens an ordered hop diagram,
> without geolocation. UDP, country mapping, and extended probe options below
> refer to the historical executable (LEGACY).

KOS has a small IPv4 stack in the kernel that reaches the Internet through the
Intel e1000 NIC: `ping` and `traceroute` send real ICMP packets, and hostnames
resolve through a real DNS server.

```
root@kos:/# ping -c 3 www.google.es
PING www.google.es (216.58.204.163) 56(84) bytes of data.
64 bytes from 216.58.204.163: icmp_seq=1 ttl=62 time=16.135 ms
64 bytes from 216.58.204.163: icmp_seq=2 ttl=62 time=16.651 ms
64 bytes from 216.58.204.163: icmp_seq=3 ttl=62 time=14.937 ms

--- www.google.es ping statistics ---
3 packets transmitted, 3 received, 0% packet loss, time 2015ms
rtt min/avg/max/mdev = 14.937/15.907/16.651/0.732 ms

root@kos:/# traceroute www.google.es
traceroute to www.google.es (216.58.205.67), 30 hops max, 60 byte packets
 1  10.0.2.2  1.204 ms  0.152 ms  0.161 ms
 2  172.17.0.1  0.274 ms  0.191 ms  0.203 ms
 3  216.58.205.67  21.760 ms  73.685 ms  19.902 ms
```

## Commands

| Command | Options | Notes |
|---------|---------|-------|
| `ping HOST` | `-c count` (default 4, `0` = until Ctrl+C), `-i interval` (s), `-s size` (bytes, max 1472), `-t ttl`, `-W timeout` (s) | iputils-style output and statistics. Ctrl+C or `q` stops it. |
| `traceroute HOST` | `-I` ICMP / `-U` UDP probes, `-m max_hops` (30), `-q probes` (3), `-w timeout` (s, 2) | Probes with rising TTL. Default ICMP (like `traceroute -I` or `tracert`), switching to UDP (classic Linux traceroute, ports 33434+) when hop 1 is already the destination, i.e. a NAT answers the echoes itself. |
| `ifconfig` | | Interface, addresses and MAC. |

`HOST` is a name (resolved by DNS) or a dotted quad.

### Route map (graphical desktop)

On the graphical desktop `traceroute` also opens a **Route map** window: a world
map where each hop is drawn at its location, linked in order, with a table of
hop, address, country, AS and best round-trip time. The terminal line of each
hop gets the same data (`[ES AS3352]`, `[LAN]`). The keyboard stays with the
terminal, so Ctrl+C still stops the trace. In text mode nothing changes and no
location queries are made.

How hops are located (country level):

- **Public addresses**: a DNS TXT query to Team Cymru's IP-to-ASN service,
  `<d.c.b.a>.origin.asn.cymru.com`, answers
  `"3352 | 80.58.0.0/16 | ES | ripencc | ..."`. The country's label point from
  Natural Earth places the marker. Answers are cached (32 entries).
- **This machine and private hops** (10/8, 172.16/12, 192.168/16, 100.64/10, ...):
  a TXT query to `o-o.myaddr.l.google.com` returns the public address of the DNS
  resolver and, when the resolver forwards it, the client's subnet
  (`edns0-client-subnet`); that subnet (or the resolver) is located as above.
- Several hops in one country are fanned out on a ring around its point.

Limits: the country is the one the network is **registered** in, not where the
router physically is. Large networks registered in one country (Google, Amazon,
Cloudflare...) show there even when the hop is in a local data centre. The hop
IP addresses (and, for "home", the resolver's view of your subnet) are sent to
these public DNS services.

The map data (`kernel/src/ui/world_map_data.cpp`: a 0.5° land mask and 236
country points) is generated from Natural Earth (public domain) with
`tools/gen_worldmap.py`; the script's header lists the source files.

## Architecture

```
ping.c / traceroute.c                 apps (/bin)
    │  kos_net_ping / kos_net_resolve / kos_net_geo / kos_routemap_* / kos_uptime_us
    │                                   (lib/libc/net.h)
    ▼
syscall table @ 0x00100000            src/lib/syscall_table_init.cpp
    ▼
net::stack  (src/net/netstack.cpp)    Ethernet, ARP (cache + replies), IPv4,
    │                                 ICMP (echo, time exceeded, unreachable),
    │                                 UDP, DNS client (A, TXT), DHCP client, TSC clock
    │           (src/net/geo.cpp)     country/AS lookup for the route map
    │           (src/ui/route_map.cpp) route map window, drawn by the window manager
    ▼
nic.cpp → e1000.cpp                   TX/RX descriptor rings, polled
```

- **Byte order.** Every header field is written and read byte by byte in network
  order; addresses inside the stack are host-order integers
  (`a.b.c.d == a<<24 | b<<16 | c<<8 | d`).
- **Routing.** Destinations on the local subnet are reached directly; everything
  else goes through the gateway's MAC (resolved by ARP and cached).
- **Receive path.** Frames are processed as soon as the RX ring is polled: by
  the blocking calls themselves (so latency does not depend on the 100 Hz
  timer), by the `networkd` thread every 10 ms and by the window manager tick.
  The e1000 rings are protected by disabling interrupts while they are touched.
- **Replies.** The stack answers ARP requests for its address and ICMP echo
  requests (so the host can ping KOS).
- **Timing.** Round-trip times come from the TSC, calibrated at start-up against a
  50 ms one-shot of PIT channel 2 (`netstack: TSC MHz` in the log).
- **Limits.** No IP fragmentation, no TCP yet, one DNS query at a time, up to four
  ICMP probes in flight.

## Configuration

The `NetworkManager` service reads `/etc/network.cfg` (keys IFNAME, MODE, IP,
MASK, GW, DNS). With `MODE=dhcp` it runs a DHCP exchange (DISCOVER, OFFER,
REQUEST, ACK; `NetworkManager: DHCP lease from: ...` in the log) and takes the
address, mask, gateway and DNS server from the lease (a `DNS=` key in the file
wins over the lease's). Without an answer within 6 s it falls back to the QEMU
defaults (IP 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3) and the desktop
widget shows `DEFAULT` instead of `DHCP`. The lease is not renewed. It then
starts the stack (`netstack: up, ip: ...` in the log) and writes
`/var/run/net/*` and `/etc/resolv.conf` for userland.

### Desktop network widget

Top right of the desktop: link state and mode (DHCP / DEFAULT / STATIC), the
machine's address, gateway, MAC and DNS server, then what the Internet sees:

- `PUB`: the public address of your connection. The `networkd` thread asks
  Google's authoritative name servers (216.239.32.10, 216.239.34.10) for
  `o-o.myaddr.l.google.com` TXT, which they answer with the address the query
  came from. Refreshed every 10 minutes (every 30 s while it fails).
- `AS`: the provider's autonomous system and country (Team Cymru, as for the
  route map).
- `ISP`: the provider's registered name, from `AS<n>.asn.cymru.com` TXT.

With QEMU user networking the machine's own address is the virtual one
(10.0.2.15), behind QEMU's NAT: your PC's LAN address is not visible from
inside. With a bridged network the DHCP client gets an address from your
router like any other machine on the LAN.

## Running with Internet access

The guest needs a network backend that forwards ICMP and DNS.

### Docker (recommended)

```bash
make docker-build
make docker-run            # QEMU user-mode NAT: ping and DNS work
make docker-run NET=tap    # routed NAT: traceroute shows every hop
```

- **`NET=user`** (default) uses QEMU's user-mode NAT (slirp). `ping` and DNS work,
  but slirp sends echo requests through a host ICMP socket and answers them
  itself: it reports a fixed `ttl=255` and the guest's TTL is lost, so
  `traceroute` shows the destination as hop 1.
- **`NET=tap`** connects QEMU to a tap device inside the container
  (10.0.2.2 and 10.0.2.3 live on it), which routes and masquerades the guest's
  traffic and sends DNS to the container's resolver. TTLs drop at every router
  and ICMP "time exceeded" messages come back, so `traceroute` sees real hops.
  The container needs `--cap-add NET_ADMIN --device /dev/net/tun
  --sysctl net.ipv4.ip_forward=1`, which `make docker-run NET=tap` adds.
  Under Docker Desktop (Windows/macOS/WSL) the hops beyond the Docker VM are
  hidden by Docker Desktop's own userspace NAT, whatever the mode or probe type
  (it does not return ICMP "time exceeded" to containers): a trace shows
  10.0.2.2 and 172.17.0.1 and then `*`. In auto mode traceroute then stops after
  3 silent hops and ends with the destination, reached by an ICMP echo (which
  the NAT does relay), so the map still links your network to it. With Docker
  Engine on Linux every hop shows.
  **For real hops on Windows/WSL run QEMU directly** (`make qemu` in the build
  directory).

### QEMU on the host

The CMake `qemu*` targets use `-netdev user,id=net0 -device e1000,netdev=net0`.
Pinging the gateway (10.0.2.2) and DNS always work. What happens to traffic for
the Internet depends on whether the host lets unprivileged users open ICMP
sockets:

```bash
cat /proc/sys/net/ipv4/ping_group_range            # "1 0" means not allowed
sudo sysctl -w net.ipv4.ping_group_range="0 2147483647"
```

| `ping_group_range` | `ping` to the Internet | `traceroute` |
|--------------------|------------------------|--------------|
| allowed (Docker's default) | works (`ttl=255`, made up by slirp) | destination shown as hop 1 |
| `1 0` (WSL/Ubuntu default) | times out | real hops (slirp forwards probes as UDP with the guest's TTL), but the destination itself does not answer |

For both at once use Docker with `NET=tap`, or a tap/bridge backend on the host.

## Troubleshooting

Look for these lines in the serial log / journal:

- `e1000: driver activated with TX/RX rings`
- `netstack: up, ip: 10.0.2.15` and `netstack: TSC MHz: ...`
- `NetworkManager: IPv4 stack ready [ OK ]`

| Symptom | Likely cause |
|---------|--------------|
| `ping: network unavailable` | No e1000 NIC (add `-device e1000,netdev=net0`) or the network service is off in `/etc/services.cfg`. |
| `From 10.0.2.15 ... Destination Host Unreachable` | The gateway did not answer ARP: wrong `GW` in `/etc/network.cfg` or no `-netdev`. |
| `Name or service not known` | DNS server unreachable or wrong `DNS`; try an IP address. |
| Internet pings time out, the gateway answers | Host `ping_group_range` (see above). |
| `traceroute` shows the destination at hop 1 | QEMU user-mode NAT with ICMP sockets; traceroute switches to UDP on its own (or use `-U`). |
| `traceroute` stops after 172.17.0.1 | Docker Desktop's NAT; run QEMU directly on the host. |

## Session MAC for the E1000 Ethernet adapter

- `mac` shows the active and original addresses.
- `mac random` chooses a new locally administered unicast MAC and applies it to
  the E1000 adapter and the IPv4 stack. `mac restore` reapplies the address
  read when the adapter was initialized. Changing it requires root.
- The NET widget shows **ACT** (active, cyan) and **ORG** (original, amber).
  The driver's permanent address is not rewritten; the change is session-only.
- DHCP is requested again after a change. If DHCP does not answer, the command
  attempts to restore the previous MAC and IPv4 configuration. Static IPv4
  settings are retained. The change can interrupt existing connections.
- This controls KOs Ethernet frames on the local link, not the public IP,
  browser identity or the physical host's adapter when KOs runs in a VM.

The same command is packaged as `/bin/mac.elf` on new FAT32 disk images.
Both entry points use the same permission check and network implementation.
Installing a newer ISO does not update an existing persistent FAT disk.
With the VM stopped and the disk backed up, copy the new binary from the
matching build without recreating the disk:

```sh
mcopy -o -i /path/to/persistent/disk.img disk/bin/mac.elf ::/BIN/MAC.ELF
```

A new `mac.elf` needs the matching updated KOs kernel.
