# Portcheck: TCP diagnostics in Ring 3

Portcheck is included in the normal image as the Ring 3 system executable
`/bin/portcheck.uelf`. It shares the trusted applet implementation and kcurses
surface with the other tools. The kernel checks that the installed ELF matches
the current kernel's embedded build before giving the foreground root process
its bounded diagnostic capability. A copied, modified or user-provided ELF
does not acquire this capability.

    cmake -S . -B /tmp/kos-portcheck
    cmake --build /tmp/kos-portcheck --parallel 4 --target iso diskimg

No special network build flag is necessary for a normal image. Explicitly
selected network/test fixtures keep their original, separate grant policy.
Older persistent disks are not overwritten: install the matching executable
from the new seed (or boot a new disposable seed) after rebuilding.

    portcheck 192.168.1.10 22 23 80 443
    portcheck 10.0.2.2              # inside QEMU: the host machine
    /bin/portcheck.uelf --text 192.168.1.10 22 443
    portcheck --help

Trusted entropy is still required: the Docker build explicitly opts into
its operator-controlled QEMU VM entropy and supplies a compatible CPU.
Generic physical/VM ISOs preserve the existing explicit entropy boot policy
(see [browser entropy](browser-entropy.md)); unsupported or unauthorized
entropy fails closed, never falling back to predictable randomness.

The same TCP transport also carries `ipinfo`'s WHOIS questions (#444):
port 43 of public servers, opened by the kernel's ipinfo launcher itself
under a separate policy (`WhoisEndpoint`), and `ipinfo`'s RDAP: port 443 of
the (at most two) registry servers its launcher chose, for the `/bin/ipinfo.uelf`
process alone (`RdapEndpoint`, [ipinfo-tls.md](ipinfo-tls.md)). Neither grants
portcheck anything more, nor any other program TCP
([networking.md](networking.md#ipinfo)).

Targets must be a single on-link private IPv4 address on a network you are
authorized to diagnose; the kernel rejects public and off-link addresses.
The default list is 12 common ports; explicit lists accept up to 16 unique
TCP ports. UDP, address ranges, parallel scanning, and active protocol
identification are outside this diagnostic profile.

While it runs, the panel shows a progress bar with the port being checked,
the elapsed time and a spinner (also on the row being probed), so a silent
port that waits for its timeout is visibly still in progress. When it
finishes, a summary line counts the ports and the open, closed and silent
ones (`12 ports in 1.4 s: 2 open, 10 closed, 0 no reply`); the text output
ends with the same line. If the kernel refuses the target, the panel says
"Stopped" instead of "Complete", marks the remaining ports SKIPPED and
explains why with this machine's network, for example
`Denied: 192.168.1.10 is outside this network 10.0.2.0/24` followed by
`Try an address on 10.0.2.0/24, e.g. the gateway 10.0.2.2`. Inside QEMU or
the Docker image the guest's network is QEMU's 10.0.2.0/24, not the host's
LAN, so a host LAN address is refused; 10.0.2.2 reaches the host itself.

The table reports OPEN (connection succeeded), CLOSED (verified TCP
connection refusal), NO REPLY (timeout, not a confirmed closed port),
DENIED, DISABLED, or NET ERROR. Green/red/yellow distinguish the main
states. Up/Down scroll the completed panel; Q cancels or exits. The text
fallback prints the same results.

EXPECTED means the conventional service associated with the port, based on
the [IANA service names registry](https://www.iana.org/assignments/service-names-port-numbers/).
OBSERVED means a recognizable unsolicited greeting (if received); no
application data is sent, and raw banners are not printed. Port 22 or an
SSH greeting does not establish that SFTP is enabled. Port 443 does not
prove HTTPS; an HTTPS service usually waits for a TLS client hello.

Verification uses an isolated synthetic QEMU e1000 peer, a scripted SSH
greeting, TCP refusal and a silent port. The policy test verifies grants
and address restrictions. No external targets are contacted.

    g++ -std=c++17 -Wall -Wextra -Werror -I kernel/include tools/tests/portcheck_policy_test.cpp -o /tmp/portcheck-policy-test
    /tmp/portcheck-policy-test
    cmake --build /tmp/kos-portcheck --target portcheck-test

Local verification on the normal build: the seed contains a VFAT
`/bin/portcheck.uelf` (ELF32/i386) identical to the trusted kernel build.
All four synthetic QEMU profiles passed (text and graphical, 1 and 4 vCPU).
A fifth text profile corrupts one byte of the disposable executable and
checks that the launcher refuses it; ordinary Ring 3 TCP and DNS
requests remain denied. The opt-in web and DNS fixture CMake profiles
retain their original network capability definitions.
