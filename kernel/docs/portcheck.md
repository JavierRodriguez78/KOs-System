# Portcheck: TCP diagnostics in Ring 3

Portcheck is included in the normal image as the Ring 3 system executable
`/bin/portcheck.uelf`. It is a dedicated verified ELF32/i386 application with its own bounded pixel
surface in graphical mode and the existing kcurses table in text mode. The kernel checks that the installed ELF matches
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

Choose a single IPv4 address you are authorized to diagnose. The kernel
allows on-link RFC1918 private targets and ordinary non-private unicast
targets reached by the configured IPv4 route (including the default gateway
for an off-link target). Off-link private, CGNAT, local-self, loopback,
link-local, broadcast and multicast destinations remain refused. The
diagnostic role is still restricted to the verified foreground root
application; it cannot send application payloads, listen or resolve DNS.
The default list is 32 common ports; explicit lists accept up to 32 unique
TCP ports, space or comma separated (e.g. `22,80,443,8443`). UDP, address ranges, parallel scanning, and active protocol
identification are outside this diagnostic profile.

While it runs, the panel shows a progress bar with the port being checked,
the elapsed time and a spinner (also on the row being probed), so a silent
port that waits for its timeout is visibly still in progress. When it
finishes, a summary line counts the ports and the open, closed and silent
ones (`32 ports in 5.4 s: 2 open, 30 closed, 0 no reply`); the text output
ends with the same line. If the kernel refuses the target, the view says
"Stopped" instead of "Complete", marks remaining ports SKIPPED and explains
a missing IPv4 configuration, gateway, or scope/authorization problem.
In QEMU, private hosts on a different physical LAN remain outside the
allowed local scope; the guest can reach public destinations through its
virtual gateway if the host routing/NAT permits it.

In the graphical desktop, a separate native Ring 3 window opens in the
desktop's available work area (up to 800 × 600 client pixels). It fits all
32 default ports in the same view when the height permits, with adaptive
row spacing, progress, final summary and the same state colors. On smaller
surfaces, Up/Down and PageUp/PageDown navigate the completed results; the
320 × 240 window remains the fallback if a large surface is unavailable. Q,
Escape or the window close button exits or cancels an active probe. No
result table is dumped into the graphical terminal afterward. In text
mode the existing kcurses interface remains; `--text` explicitly requests
line-oriented terminal output in either mode.

The table reports OPEN (connection succeeded), CLOSED (verified TCP
connection refusal), NO REPLY (timeout, not a confirmed closed port),
DENIED, DISABLED, BUSY or NET ERROR. A bounded wait on a local mailbox
capacity refusal lets the previous connection finish draining; no SYN was
emitted and network outcomes are never retried. Green/red/yellow distinguish the main
states. Up/Down scroll the completed kcurses panel; Q cancels or exits. The text
fallback prints the same results.

EXPECTED means the conventional service associated with the port, based on
the [IANA service names registry](https://www.iana.org/assignments/service-names-port-numbers/).
OBSERVED means a recognizable unsolicited greeting (if received); no
application data is sent, and raw banners are not printed. Port 22 or an
SSH greeting does not establish that SFTP is enabled. Port 443 does not
prove HTTPS; an HTTPS service usually waits for a TLS client hello.

The OS hint summarizes explicit, complete printable OpenSSH identification
lines from successful connections, e.g. an Ubuntu or Debian package label,
OpenSSH_for_Windows, or BSD/Darwin tokens. The source port(s) are shown.
Generic SSH, port numbers alone, silence and truncated greetings yield
Unknown; incompatible hints yield Mixed hints. Host OS is not established by
this evidence: proxies, containers or misleading greetings are possible.
No active fingerprint probes, raw packets, queries or application payloads
are added, and raw greetings are never displayed.

Verification uses isolated synthetic QEMU e1000 peers (on-link and a
routed documentation IPv4 address), a scripted SSH greeting, TCP refusal
and a silent port. No external targets are contacted. The policy test verifies grants
and address restrictions. No external targets are contacted.

    g++ -std=c++17 -Wall -Wextra -Werror -I kernel/include tools/tests/portcheck_policy_test.cpp -o /tmp/portcheck-policy-test
    /tmp/portcheck-policy-test
    cmake --build /tmp/kos-portcheck --target portcheck-test

Local verification on the normal build: the seed contains a VFAT
`/bin/portcheck.uelf` (ELF32/i386) identical to the trusted kernel build.
The QEMU matrix covers both route types, text and graphical, 1 and 4 vCPU.
Additional profiles exercise cancellation via the real window close button
(no next probe), corrupted/missing executables and private homonyms.
Ordinary Ring 3 TCP and DNS requests remain denied. The opt-in web and DNS fixture CMake profiles
retain their original network capability definitions.
