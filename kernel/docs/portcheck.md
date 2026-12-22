# Portcheck: TCP diagnostics in Ring 3

The trusted bundled shell applet uses the shared kcurses surface, not direct
screen access. It runs in protected mode, in the foreground as root. The
normal image keeps the diagnostic grant disabled. Enable it explicitly in a
separate build:

    cmake -S . -B /tmp/kos-portcheck -DKOS_TCP_LWIP=ON -DKOS_USER_PORTCHECK=ON
    cmake --build /tmp/kos-portcheck --parallel 4 --target iso diskimg

Use trusted hardware entropy. QEMU requires explicitly authorized VM RDSEED
(see [browser entropy](browser-entropy.md)); the test runner authorizes it
only on its disposable ISO.

    portcheck 192.168.1.10 22 23 80 443
    portcheck --text 192.168.1.10 22 443
    portcheck --help

Targets must be a single on-link private IPv4 address on a network you are
authorized to diagnose; the kernel rejects public and off-link addresses.
The default list is 12 common ports; explicit lists accept up to 16 unique
TCP ports. UDP, address ranges, parallel scanning, and active protocol
identification are outside this diagnostic profile.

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
    python3 tools/portcheck_qemu_test.py /tmp/kos-portcheck/mykernel.iso /tmp/kos-portcheck/images/kos-seed.img
