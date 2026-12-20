#!/usr/bin/env bash
# Run the e1000/IPv4 acceptance matrix (#156) using only local QEMU peers.
set -euo pipefail

src=$(cd -- "$(dirname -- "$0")/.." && pwd)
build_root=$(mktemp -d)
printf 'Builds and logs: %s\n' "$build_root"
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
for cpus in 1 4; do
    KOS_QEMU_CPUS=$cpus run normal ring3-net-test
    mv -- "$build_root/normal-test.log" "$build_root/normal-${cpus}vcpu-test.log"
done

printf '\nAll e1000/IPv4 profiles passed. Logs: %s\n' "$build_root"
