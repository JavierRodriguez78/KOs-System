#!/usr/bin/env bash
# Compare e1000/IPv4 under TCG or KVM using only local QEMU peers (#156/#236).
set -euo pipefail

src=$(cd -- "$(dirname -- "$0")/.." && pwd)
export KOS_QEMU_ACCEL="${KOS_QEMU_ACCEL:-tcg}"
export PYTHONDONTWRITEBYTECODE=1
if [[ $# -gt 1 || ( $# -eq 1 && $1 != --preflight ) ]]; then
    printf 'Usage: KOS_QEMU_ACCEL=tcg|kvm %s [--preflight]\n' "$0" >&2
    exit 2
fi
python3 -B "$src/tools/qemu_accel.py" --preflight
if [[ $# -eq 1 ]]; then exit 0; fi

build_root=$(mktemp -d)
printf 'Accelerator: %s. Builds and logs: %s\n' "$KOS_QEMU_ACCEL" "$build_root"
{ git -C "$src" rev-parse HEAD; qemu-system-i386 --version; uname -smr; } > "$build_root/environment.log"
trap 'printf "Matrix failed; see logs in %s\n" "$build_root" >&2' ERR

run() {
    local profile=$1 target=$2
    shift 2
    printf '\n== %s: %s ==\n' "$profile" "$target"
    cmake -S "$src" -B "$build_root/$profile" "$@" 2>&1 |
        tee "$build_root/$profile-configure.log"
    cmake --build "$build_root/$profile" --parallel "${JOBS:-4}" --target "$target" 2>&1 |
        tee "$build_root/$profile-test.log"
}

# Instrumentation in one fixture can change another profile's traffic.
# In particular, never leave the delayed RX drain on for DHCP/IP tests.
run tx e1000-tx-test -DKOS_E1000_TX_TEST=ON
run rx e1000-rx-test -DKOS_E1000_RX_TEST=ON
run recovery e1000-recovery-test -DKOS_E1000_RECOVERY_TEST=ON
run tcp tcp-lwip-test -DKOS_TCP_LWIP=ON -DKOS_TCP_LWIP_TEST=ON
run tcp-server tcp-server-ipv4-test -DKOS_TCP_LWIP=ON -DKOS_TCP_SERVER_TEST=ON
run tcp-ring3 ring3-browser-tcp-test -DKOS_TCP_LWIP=ON -DKOS_TCP_MAILBOX_TEST=ON -DKOS_RING3_TCP_TEST=ON
for cpus in 1 4; do
    KOS_QEMU_CPUS=$cpus run normal ring3-net-test
    mv -- "$build_root/normal-test.log" "$build_root/normal-${cpus}vcpu-test.log"
done

printf '\nAll e1000/IPv4 profiles passed with %s. Logs: %s\n' "$KOS_QEMU_ACCEL" "$build_root"
