# e1000 validation: TCG, KVM and physical hardware (#236)

The accelerator and the guest PCI device are separate things: QEMU's
`e1000` is an emulated 82540EM even when the CPU uses KVM. A passing KVM
run does not validate any physical NIC. A failure to open `/dev/kvm`
does not reproduce a KOs driver failure.

Run the same private matrix on a Linux host with QEMU and the usual build
tools. No image is written to a physical disk. The fixtures use disposable
FAT copies, private QEMU sockets or loopback forwards with restricted
SLIRP. They do not require a bridged network, Internet access or root.

```sh
KOS_QEMU_ACCEL=tcg bash tools/e1000_ipv4_matrix.sh
KOS_QEMU_ACCEL=kvm bash tools/e1000_ipv4_matrix.sh --preflight
KOS_QEMU_ACCEL=kvm bash tools/e1000_ipv4_matrix.sh
```

The preflight starts QEMU paused, without a guest or NIC, and asks QMP
whether KVM is enabled. It exits 77 if the caller cannot open the KVM
device. An initialization error is reported before running the guest,
and there is no fallback to TCG. The printed output directory contains
`preflight.log` and `results.tsv`, with status, exit code and elapsed seconds
for each attempted stage (`pass`, `fail`, or `not_run` for preflight exit 77).
A missing profile was never started. Even with `--preflight` or exit 77,
`environment.log` records the requested accelerator, commit, tracked
worktree status, host kernel and QEMU version when available. A full run
adds the configure/test logs for each profile, including normal 1 and 4 vCPU.
An invalid QMP response fails preflight rather than being treated as
successful acceleration or as a driver result.

Run the host-only preflight regression tests with:

```sh
python3 -B tools/tests/qemu_accel_preflight_test.py
```
No hardware result is inferred from this report.

| Target | Expected evidence |
| --- | --- |
| TX and RX | Exact test frames and descriptor reclamation at 1 and 4 vCPU |
| Link recovery | Link changes and watchdog recovery without reboots |
| TCP client and server | Private peers, exact bytes, failure/timeout paths, capacity and close |
| Ring 3 TCP | Two isolated processes, ownership, cancellation and exit cleanup |
| Normal image | Read-only network regression with e1000 and without a NIC |

## Current evidence

- **TCG:** the full private matrix passed locally at 1 and 4 vCPU,
  including exact TX/RX frames, link recovery and DHCP, TCP client/server,
  concurrent Ring 3 sockets and normal-image network regressions. Use the
  matrix logs to record the exact revision and guest configuration.
- **KVM:** not run on the Windows/WSL test host. The unprivileged process
  received `Permission denied` opening `/dev/kvm`, before any guest boot.
  The historical boot hang remains unverified on this environment.
- **Physical:** no matching Intel NIC was available in the host inventory.
  No physical e1000, link, MTU or traffic result is claimed.

## Physical follow-up

Use an isolated lab PC and spare network segment. Verify the PCI ID before
booting KOs and physically disconnect internal storage. Use a disposable
boot and data setup, not an installed system. The driver recognizes the
Intel vendor ID `8086` and the configured IDs `100e` (82540EM), `100f`
(82545EM) and `1004` (82543GC); recognition is not a support claim.

Before booting KOs, run this from Linux (prefer a native boot for physical
inventory):

```sh
python3 -B tools/e1000_hardware_preflight.py
```

This read-only check lists matching PCI IDs and, where Linux has bound an
interface, the Linux link and MTU. It sends no traffic, needs no privileges,
and emits neither MAC nor IP addresses. Exit 77 means the PCI inventory is
unavailable or has no matching device. A matching ID is only a candidate:
VMs may emulate it, WSL may not expose the host NIC, and the Linux link
does not establish that KOs can use it.

Record the commit, boot mode, PCI ID/revision, negotiated link and MTU,
then compare local traffic and link recovery with a known peer. Preserve
serial logs and relevant `netstats` counters, without recording public IPs,
MAC addresses or unrelated host identifiers. Record any unsupported boot,
network or device limitation as **not run**, and keep untested variants
explicitly unverified. Connect a spare compatible NIC or use a separate
native Linux host with KVM access to complete the remaining rows.
