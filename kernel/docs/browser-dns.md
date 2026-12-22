# Cancellable DNS A in protected mode (issue #164, fixture)

This first slice is opt-in with `KOS_RING3_DNS_TEST=ON`. It talks only
to the existing synthetic QEMU responder at 10.0.2.2, when configured
as the guest resolver, grants access only to the bundled runuser probe
pinned to CPU0, and permits only the fixture names under
`.test`. Normal kernels do not dispatch the experimental opcodes, and
the browser continues to use only offline content. Ping and traceroute
keep their existing resolver.

| Operation | Registers EBX / ECX / EDX | Result |
| --- | --- | --- |
| DNS_START (50) | name pointer / byte length (no NUL) / timeout in ms | Positive owned handle |
| DNS_POLL (51) | handle / IPv4 pointer / zero | Pending, explicit error, or IPv4 word on success |
| DNS_CLOSE (52) | handle / zero / zero | Cancels and invalidates the handle |
| DNS_TAKE (88) | handle / result pointer / result size (8) | Copies a completed result and retires the handle |

For i386 clients, `<kos/user_dns.h>` provides the nonblocking
`kos_user_dns_start`, `kos_user_dns_take`, and `kos_user_dns_cancel`
wrappers. The application can yield between `E_AGAIN` results and need
not close a handle after a successful take, even if the lookup failed.
Keep cancellation explicit while the handle remains pending.

At most four requests system-wide and two per process. Polling attempts
at most one send (ARP or UDP) and never waits on the interface. Poll
again after yielding or sleeping. A result read with DNS_POLL remains
available until close or take. DNS_TAKE delivers the query status and an
IPv4 word (zero on failure) as a fixed-size record. It returns E_AGAIN
without touching the output while pending, and E_HANDLE for stale handles.
A wrong output size or invalid address does not consume the result; a
successful copy frees the slot for the next query, even on timeout. Process reaping clears abandoned requests; late packets
cannot populate a released slot. A response must match the configured
resolver, destination address and port, DNS transaction ID, and original
question. The bounded decoder accepts a CNAME chain and matching A data
in the answer section, never unrelated A records. If an answer includes
only a CNAME, polling can query its final target when that name is also on
the fixture allowlist. The request keeps the same handle and original
deadline; each new question uses a fresh DNS ID and UDP source port. A
shared budget of four alias edges bounds chains across replies. It rejects invalid
compression and reports TC explicitly (`E_TOO_LONG`); there is no TCP
fallback yet. NXDOMAIN and no matching A return `E_NOT_FOUND`.

This is not a production resolver or an Internet security claim: there
is no DNSSEC or cache and arbitrary names remain forbidden.
The default private fixture is deterministic for regression tests.
A second build, `-DKOS_RING3_DNS_TEST=ON -DKOS_RING3_DNS_SEEDED_TEST=ON`,
requires the existing authorized RDSEED source for every new question,
including CNAME follow-up. The opaque handle is independent of the wire
ID and port. It chooses an unbiased port within 40000–47999 and an
independent 16-bit ID; a bounded bitmap prevents port reuse during the
boot. No seed returns E_UNAVAILABLE; exhausted or repeatedly colliding
port draws return E_CAPACITY. Neither failure sends a query or consumes
a new user handle. Retransmissions use the current tuple; there is no
weaker fallback. This finite allocation is for the pilot, not a general
long-lived resolver. The TCP worker remains fixture-only and normal
images expose neither API.

The same ring3-browser-dns-test target runs the seeded variant with an
untrusted and explicitly authorized RDSEED VM at 1 and 4 vCPU, using
the private Ethernet fixture. No authorized seed must produce zero DNS
packets. The trusted variant covers alias, timeout, reuse, cancellation
and two processes. Host allocator tests exercise rejected draws, seed
failure, collisions and complete exhaustion; they never log seed bytes.

Host:

    c++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -no-pie -I kernel/include tools/tests/dns_a_test.cpp -o /tmp/kos-dns-a
    /tmp/kos-dns-a

QEMU (1 and 4 vCPU, no external traffic):

    cmake -S . -B /tmp/kos-dns-fixture -DKOS_RING3_DNS_TEST=ON
    cmake --build /tmp/kos-dns-fixture --target ring3-browser-dns-test

The Ring 3 probe checks two overlapping requests to the deliberately silent
fixture name. Taking either completed result reports a timeout with no
address, releases the slot, and makes the old handle invalid. The same
process reuses both slots and resolves two requests with fresh handles. The harness verifies that both fixture names went over the
private link. It also checks a two-response CNAME lookup and verifies
that an alias outside the allowlist returns an explicit error without
sending a follow-up query.

## Graphical progress under a delayed DNS answer

In the same isolated DNS-fixture build, run
`cmake --build <build-dir> --target ring3-dns-gui-progress-test`.
A private Ethernet peer receives a `route.test` A query but withholds the
answer until a second visible terminal tab handles input and draws fresh
`free` output. The first tab then verifies the synthetic address, cancels
another pending query and rejects its retired handle. Run without external
network access; the fixture uses a private socketpair, not a host resolver.
QEMU covers 1 and 4 vCPU with a static guest address in both cases.

## Two protected DNS processes (#164)

The text-mode fixture also starts two Ring 3 processes under the same UID.
One issues a silent request and an NXDOMAIN query; the other expects a
successful A result. The host withholds answers until it sees all three
questions in this case. Each owner consumes its own result, the first
cancels its outstanding request, and the harness requires two successful
exits. This tests concurrent queries using the private resolver; it does
not enable DNS in normal images.
