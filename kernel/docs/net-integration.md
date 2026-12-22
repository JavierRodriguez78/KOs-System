# Offline e1000 / IPv4 / TCP integration (#237)

Run `make net-integration-test` on Linux with the normal CMake kernel build
dependencies, Python 3, QEMU, iproute2 and util-linux. The default runs all
groups; for example, `NET_GROUP=transport JOBS=4 make net-integration-test`
runs the TCP endpoints, allocator checks and socket inventory. `NET_GROUP=passive`
runs the kernel backlog, Ring 3 accept over e1000 and guest loopback, and
incoming `ss` in separate images. The same groups run as separate jobs in
GitHub Actions on PRs and main. Configure and test logs are kept in the
temporary directory printed by Make and uploaded by CI, together with a
`results.tsv` table of profile, stage, outcome, exit code and elapsed
seconds. If configuration fails, that profile has no test row. Other
profiles still run under their existing deadlines; any failed profile
fails the group.
Use separate checkouts for simultaneous groups because CMake also writes
generated app binaries under the checkout's `disk/bin`.

| Group | Coverage (QEMU TCG, 1 and 4 vCPU) |
| --- | --- |
| driver | Exact e1000 TX/RX frames, full rings, link loss under load, watchdog recovery; DHCP recovery at 4 vCPU |
| transport | KOs client against a controlled peer: exact 64 KiB each way per stream, lost SYN and retransmission of one dropped outbound data segment, reordering, one duplicate segment, zero window, timeout/cancel and reconnect. KOs listener: bind/rebind, two live sessions, exact 64 KiB each way per peer, graceful FIN, idle timeout and reuse. Read-only fixture inventory with privileged/unprivileged checks. A separate [lwIP memory profile](tcp-ipv4-client-memory.md) verifies that peak counts stay within their configured limits and live counts return to baseline. |
| ring3 | Two independent owned TCP streams, rejection of foreign handles, exit/cancel cleanup and timeouts. The live-exit probe verifies six successive owner exits for the same peer, resource reuse and resets observed on the isolated NIC. The outgoing `ss` probe holds two real connections under different UIDs, checks each sees only its own row, and checks root sees no stale rows after exit. A second graphical terminal remains responsive while the first waits for a deliberately delayed TCP reply. Separately, asynchronous DNS and slot cleanup against a controlled resolver, plus a second graphical terminal that stays responsive while a DNS reply is withheld. |
| ring3-memory | Three real Ring 3 loopback exchanges (8 KiB per direction), including FIN/cancel/rebind; peak heap and pool counts, zero live mailbox slots and natural return to baseline. |
| dns-seeded | Host-checked bounded DNS ID/port allocation; private DNS with authorized RDSEED, and no query without authorized seed. |
| dns-app | Actual disk-loaded ELF32 apps, explicit private resolver grant, concurrent request isolation, A/NXDOMAIN, cancellation and no DNS packets without authorized seed. |
| local-app | Disk-loaded ELF32 server/client on explicitly granted localhost; default-deny and non-root rejection, foreign-handle isolation, close/rebind, no TCP output on private e1000. |
| e1000-app | Explicit private server on static/DHCP e1000: two exact 8 KiB exchanges, close/cancel, owner exit and rebind, denial outside the private link. |
| client-app | Disk-loaded protected TCP client, explicit per-process grant, two concurrent GUI sessions with independent handles, timeout/cancel and exact data transfer. |
| net-app | Combined private DNS and TCP, separate grants, seeded DNS/ISN/port policy, resolved endpoint rejection, exact transfer with FIN or cancel/reset. |
| web-app | Root-authorized opt-in routed IPv4 DNS and TCP to ports 80/443 with controlled peers, DNS errors/cancellation, ingress and egress policy, static/DHCP and concurrent GUI clients. |
| passive | Bounded backlog and early data with the synthetic owner; in a separate image, two real Ring 3 owners accept from the isolated host, retry a failed result copy, verify 8 KiB per direction per accepted stream, and free the port after exit. A third stream repeats the transfer after closing its listener. A guest-only loopback image boots without an emulated NIC and verifies two successive byte exchanges, reset after owner exit and rebind. An additional image verifies that `ss` hides unaccepted connections and drops the accepted row after owner exit. |
| ipv4 | Normal image with and without e1000, ICMP and DNS ping, UDP traceroute fallback and graphical route map using local fixtures. |

The tests use disposable images and separate fixture builds. They run in a
Linux network namespace with only loopback active, never on a physical NIC.
Package installation in CI happens before that boundary. In CI only
namespace creation uses elevated privileges; the build and QEMU run as
the regular runner user. A local host that blocks user namespaces fails
rather than running the suite on its normal network.

Each configure is capped at two minutes and each profile's build and tests
at eight. The sustained echo gates its loop at 60 seconds, with a bounded
socket wait and 1 KiB host requests; it reports elapsed time. The echo fixture
caps each session at 72 KiB without enlarging its fixed buffers. These limits
are regression guards, not throughput or peak-memory claims.
The Ring 3 e1000 profile separately sends 16 patterned 512-byte rounds and
verifies the guest's transformed response exactly before the next round.
It logs the duration for every stream and fails if the exchange takes
more than 10 seconds. The Ring 3 transfer keeps a single 512-byte buffer
in the application; it does not measure total per-process memory.
The same e1000 profiles sample `netstats` before and after the three
connections. They require at least twice the configured descriptor count
in both TX reclamation and RX processing, with no reset between samples.
These are whole-profile deltas, including connection setup, ACKs and
cleanup. They prove reuse of the rings during the isolated profile, not
a count of payload-only packets or a physical NIC test.

The NIC-less two-process Ring 3 profile uses the shared stream ABI. Each
pair exchanges 16 patterned 512-byte rounds (8 KiB per direction),
validates the bytes at both endpoints, and verifies foreign read/write,
poll, close and cancel denial. The harness requires three successive
sessions (FIN, cancel with pending read, FIN), both endpoints' payload
markers and successful child cleanup; it reports elapsed time per pair
with the existing 20-second wait bound. No kernel synthetic peer or
physical network is used.

## Pilot per-process authorization (#164)

The network syscall dispatcher uses a single scheduler grant snapshot for
DNS and TCP. It checks the current live user task and its operation-specific
role; credential and network owner come from the same process record.
An invalid UID, cancelled, faulted, exited or reaped task cannot receive a
grant. A DNS grant cannot confer socket access, and a loopback client grant
cannot listen or fall back to private test selectors. The lower layers
still validate endpoint scope and handle ownership. The normal image
does not enable these syscall selectors.

The separate `NET_GROUP=ring3-memory` profile measures the sustained local
pair with lwIP statistics turned on. Six counters cover heap bytes and
TCP connected/listening PCB, segment, PBUF and packet-buffer pools.
After both processes exit and the port is reused, the worker reports its
live counts, peaks and capacities and the fixed mailbox, stream and
ingress storage sizes. It requires zero occupied slots, no pending worker
socket state, return to the initial counts and real allocation peaks.
It waits at most 140 seconds of guest time for normal FIN/TIME_WAIT
cleanup and never alters timers or forces an abort to pass.

Reference result at 1 and 4 vCPU (TCG loopback): peak lwIP heap 1,864 of
24,576 bytes; connected PCBs 2/4, segments 2/16, listening PCBs 1/2,
PBUF pool and headers 0/8 and 0/16. All six live counts returned to
zero. Fixed storage: mailbox 3,208 bytes, two streams 10,400 bytes
and ingress queue 12,064 bytes. Pool objects and bytes are different
units; these figures are not total application memory.

These memory bounds cover isolated lwIP client and protected loopback
fixtures, not production or total per-process allocations. Protected
applications now exercise real TCP accept and loopback and opt-in outbound
web transport in their dedicated profiles, not an unrestricted socket API.
No experimental fixtures are enabled in the normal image. Physical/KVM
validation remains separate (see [#236](e1000-platform-validation.md)).


## CI dependencies

The Ubuntu 24.04 jobs for Network integration and Ring 3 share
the same package setup. It uses the runner's signed Ubuntu sources
for both index refresh and installation, without editing the runner's
APT configuration. Third-party sources preinstalled on the runner are
not needed by these jobs. A failure from the Ubuntu sources still
fails the dependency step before the offline tests run.

### Explicit private DNS for disk-loaded applications (#164)

Build with `-DKOS_USER_DNS_PRIVATE=ON` (off by default; separate from
the bundled network fixture images). Root can run an ELF32 protected
application from its own home with `run-dns-user /home/users/0/app.uelf`.
Normal execution, standard users, captured/background launch and legacy mode
do not grant DNS. The i386 SDK `<kos/user_dns.h>` exposes START, TAKE and
CLOSE; the old POLL selector is disabled in this profile. Handles are
per-process, limited to two per owner and four total, and retired on exit.
No other network capability is inherited. CPU0 remains necessary for DNS.
Only the private 10.0.2.2 resolver and the existing test-name allowlist are
accepted; hardware seed authorization is mandatory, without fallback.
This is not general Internet DNS, nor enabled by default.
Run `NET_GROUP=dns-app make net-integration-test` to validate actual
disk-loaded applications in the offline QEMU matrix.

### Combined private DNS and TCP application profile (#164)

Build with `KOS_TCP_LWIP=ON` and `KOS_USER_NET_PRIVATE=ON`. This image is
opt-in, mutually exclusive with the separate TCP/DNS application and test
profiles, and has no listener. It reuses the bounded seeded DNS and TCP
client worker without enabling legacy selectors or raw frames.

A root foreground protected shell can explicitly launch
`run-net-private-user /home/users/0/program.uelf` to assign both capabilities
to the new process. The DNS-only and TCP-only launchers remain available in
this image; possession of one grant never implies the other. The ordinary
program launcher and standard users receive no grant. DNS still requires
authorized hardware entropy and the private resolver at 10.0.2.2. Only
this combined image adds the test name `tcp.test`. A returned IPv4 address
does not authorize a connection: TCP still checks the private reference
link, address 10.0.2.100 and ports 19000/19001 independently.

`NET_GROUP=net-app JOBS=4 make net-integration-test` boots separate trusted
and untrusted images in an offline QEMU socket network, at 1 and 4 vCPU.
It checks root/nonroot and seed denial, DNS-only versus TCP-only grants,
NXDOMAIN, rejection of a resolved out-of-scope address, and an actual
DNS-to-TCP application exchanging exact bytes with the bounded reference
peer. The peer validates a normal FIN and cancellation RST. This is a static
private reference test (no general Internet DNS, production TLS or physical
NIC claim). The workflow matrix includes this group and the consolidated evidence
report requires its grant, configure and test results.

### Entropy for the combined private application profile

In `KOS_USER_NET_PRIVATE`, the single TCP worker obtains independent RDSEED
words under the same explicit boot policy as private DNS. Each new outgoing
connection binds a random ephemeral port in 49152–65535 (up to eight
collision retries) and supplies a fresh, one-shot initial sequence number
through lwIP's ISN hook. Missing or unavailable entropy fails the connect
with an explicit unavailable result and no TCP frame, with no clock or
sequential fallback. The combined private profile remains fixture-only.
The opt-in routed web profile described below reuses the entropy policy; legacy fixture
configurations are unchanged.
The no-policy test repeats failed connections beyond mailbox capacity and
checks that the peer sees no ARP to the TCP destination or DNS/TCP traffic.

### Opt-in web egress profile (#164)

Build with `KOS_TCP_LWIP=ON` and `KOS_USER_NET_WEB=ON` in a separate build
directory. This profile is deliberately **off by default** and incompatible
with the private fixture profiles. It uses the same protected, bounded
per-process DNS/TCP brokers and explicit authorized
[RDSEED policy](browser-entropy.md). No seed is trusted by default. Root may
launch a protected executable under its own home from a foreground shell:

- `run-net-user /home/users/0/program.uelf`: DNS and outbound TCP.
- `run-dns-user /home/users/0/program.uelf`: DNS only.
- `run-tcp-web-user /home/users/0/program.uelf`: TCP only.

Ordinary launches and non-root users receive no grant. No listen, raw
packets, legacy test selectors or automatic network permission for a
downloaded executable. DNS accepts bounded valid host names, including
CNAME follow-ups, using the configured IPv4 resolver rather than a fixed
fixture name or address. It retains the seeded broker's four live slots
(two per process). Unlike the boot-limited reference pool, the web profile
reuses ports only after 30 seconds in quarantine, with a freshly seeded
random ID and port selection. Its 128 active/quarantine entries are bounded;
a busy pool or failed entropy returns an explicit error. A changed interface generation invalidates pending
DNS results. Truncated DNS is an explicit error; no implicit TCP fallback.
TCP connects to routable IPv4 unicast destinations on ports 80 or 443,
excluding the local address, loopback, link-local, broadcast/multicast,
invalid subnet or missing route. The worker checks the endpoint again and
filters ingress by existing active or TIME_WAIT tuple. DNS results alone
do not grant TCP authority. This is a root-authorized web transport, not
TLS, HTTP, DNSSEC, public services, arbitrary TCP ports or browser origin
isolation. LAN destinations within that grant are not authenticated.

Run `NET_GROUP=web-app JOBS=4 make net-integration-test`. The offline
reference uses a different configured DNS server and a routed documentation
IPv4 address, not the public Internet. The QEMU 1/4 vCPU scenarios cover
no grant/seed, separate grants, non-fixture names, CNAME, NXDOMAIN/truncated
DNS, cancellation of an outstanding query, forbidden addresses/ports and
unsolicited TCP tuples, normal transfer and FIN/cancel, plus two concurrent
clients in GUI tabs, foreign-handle denial, partial reads/writes and a
read timeout, with static IPv4 and DHCP. The private
fixture tests remain independent.

## Consolidated CI evidence (#237)

The Network integration workflow publishes a separate **NET matrix evidence**
job summary and the `net-matrix-report` Markdown artifact. It reads exactly one
`results.tsv` from each suite artifact, checks the required profile/stage pairs,
and combines their results with the overall matrix job conclusion. Missing,
duplicate, unexpected, malformed or failed stages make the evidence job fail.
The report records the full tested checkout SHA (including a PR merge ref),
run ID and attempt. Runner elapsed time is not guest latency or a CPU-specific
test count. Re-running a job replaces that suite's artifact for the same
workflow run; a new commit has a new run.

The reader uses the inline workflow suite list and refuses a changed or unknown
schema instead of silently omitting profiles. Add a corresponding profile/stage
mapping in `tools/net_matrix_report.py` when adding a suite. Test it with
`python3 tools/tests/net_matrix_report_test.py`.

To reproduce a report from artifacts downloaded from one workflow run:

```bash
python3 tools/net_matrix_report.py \
  --artifact-root network-results \
  --output net-matrix-report.md \
  --workflow .github/workflows/net-integration.yml \
  --revision "$TESTED_CHECKOUT_SHA" --run-id "$RUN_ID" \
  --attempt "$RUN_ATTEMPT" --job-result "$MATRIX_RESULT"
```

The `network-results` directory must hold the `network-<suite>` artifact
directories for the tested revision. Use the actual matrix job conclusion,
not an inferred success. A green report only establishes the offline automated
matrix, not hardware or production networking. The #229 roadmap remains open
until the outstanding issue acceptance and physical/KVM limitations have been
reviewed.


## Roadmap acceptance and support boundaries

The automated acceptance target is **i386, IPv4 and emulated Intel e1000
under QEMU TCG**, with 1 and 4 vCPU. It covers both real TCP directions
against controlled peers, descriptor turnover, loss/reorder/duplicate and
zero-window behavior, owner isolation, exact sustained payload and cleanup.
The incoming and outgoing `ss` probes (#235) independently verify real
socket inventory, owner/root visibility and disappearance of closed or
exited rows; no general-purpose service is listening by default.
Ring 3 DNS and client socket grants (#164) are explicit and opt-in.

| Environment | Scope |
| --- | --- |
| QEMU TCG, 1 and 4 vCPU | Reproducible offline integration reference; see exact CI revision and mandatory evidence job above. |
| Restricted QEMU SLIRP | Host/guest transport for controlled fixtures; not validation of Docker NAT or arbitrary public routes. |
| QEMU KVM | Not run on the Windows/WSL test host: permission denied opening `/dev/kvm` before guest boot. Historical hang remains unverified. |
| Physical Intel e1000 | Not run: no compatible NIC was available. See [platform matrix and follow-up](e1000-platform-validation.md) (#236). |

The roadmap milestone must not be interpreted as default public Internet
access or production-grade networking. The normal image does not grant
general sockets to applications. The web profile requires root authorization
and trusted entropy, and only allows routed outbound IPv4 TCP to 80/443;
private listeners are bounded and explicitly enabled in their own reference
profiles. IPv6, UDP sockets for general applications, arbitrary TCP ports,
TLS/HTTPS, HTTP, SSH, full POSIX socket compatibility, KVM and physical
NIC support are outside the verified scope. Hardware validation remains
tracked independently in #236.


### Recorded evidence (2026-12-22)

- PR #397: [Network integration run 51118945532](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51118945532)
  passed all 13 suites and 59/59 required stages; the independent
  [Ring 3 run 51118945518](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51118945518)
  passed. The tested PR merge ref was `c4b99a08b5165d56a21d2ee3cb0ef9f1dfb65de0`.
- After PR #397 merged, main revision
  `47f9693403e167740a06a32682b6f8f48314fa77` passed the independent
  [Ring 3 run 51136574865](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51136574865).
  [Network integration run 51136574746](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51136574746),
  attempt 1, passed 11 of 13 suites (51/59 required stages recorded).
  The ring3-memory and ipv4 jobs were cancelled at the 35-minute job
  limit while downloading Ubuntu packages, before their tests started.
  The evidence report correctly rejected the two missing artifacts.
  The original attempt does not establish a fully green matrix.
  **Attempt 2** of the same main run passed all 13 suites and 59/59
  required stages, confirmed by its successful
  [NET matrix evidence job](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51136574746/job/157961642629)
  on the exact main revision above.
- Documentation PR #398 on merge ref
  `18a23c34e7754ead047523acee5d8bc0d80aa6ce` also passed
  [59/59 required stages](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51146580326/job/157962490971)
  and its independent [Ring 3 checks](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51146580269).
  Thus the offline TCG milestone is validated. The hardware rows of
  #236 remain unverified and the epic #229 stays open until those rows
  are resolved; no default/public networking or TLS claims follow.
