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
build_root=$(mktemp -d)
printf 'Accelerator: %s. Builds and logs: %s\n' "$KOS_QEMU_ACCEL" "$build_root"
results="$build_root/results.tsv"
printf 'profile\tstage\tstatus\texit_code\telapsed_seconds\n' >"$results"
record() {
    printf '%s\t%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" "$5" >>"$results"
}
trap 'printf "Matrix failed; see logs in %s\n" "$build_root" >&2' ERR

# Preserve the host and revision even when the preflight cannot start QEMU.
{
    printf 'requested_accelerator=%s\n' "$KOS_QEMU_ACCEL"
    printf 'commit='; git -C "$src" rev-parse HEAD 2>/dev/null || printf 'unknown\n'
    if dirty=$(git -C "$src" status --porcelain --untracked-files=no 2>/dev/null); then
        if [[ -n $dirty ]]; then printf 'tracked_worktree=modified\n'
        else printf 'tracked_worktree=clean\n'; fi
    else
        printf 'tracked_worktree=unknown\n'
    fi
    qemu-system-i386 --version || printf 'qemu_version=unavailable\n'
    uname -smr
} >"$build_root/environment.log" 2>&1

started=$SECONDS
if python3 -B "$src/tools/qemu_accel.py" --preflight 2>&1 | tee "$build_root/preflight.log"; then
    record accelerator preflight pass 0 "$((SECONDS-started))"
else
    rc=$?
    status=fail
    if [[ $rc == 77 ]]; then status=not_run; fi
    record accelerator preflight "$status" "$rc" "$((SECONDS-started))"
    exit "$rc"
fi
if [[ $# -eq 1 ]]; then exit 0; fi


run() {
    local profile=$1 target=$2 started=$SECONDS rc
    local build_dir="$build_root/${MATRIX_BUILD_PROFILE:-$profile}"
    shift 2
    printf '\n== %s: %s ==\n' "$profile" "$target"
    if cmake -S "$src" -B "$build_dir" "$@" 2>&1 |
        tee "$build_root/$profile-configure.log"; then
        record "$profile" configure pass 0 "$((SECONDS-started))"
    else
        rc=$?
        record "$profile" configure fail "$rc" "$((SECONDS-started))"
        return "$rc"
    fi
    started=$SECONDS
    if cmake --build "$build_dir" --parallel "${JOBS:-4}" --target "$target" 2>&1 |
        tee "$build_root/$profile-test.log"; then
        record "$profile" test pass 0 "$((SECONDS-started))"
    else
        rc=$?
        record "$profile" test fail "$rc" "$((SECONDS-started))"
        return "$rc"
    fi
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
    KOS_QEMU_CPUS=$cpus MATRIX_BUILD_PROFILE=normal run "normal-${cpus}vcpu" ring3-net-test
done

printf '\nAll e1000/IPv4 profiles passed with %s. Logs: %s\n' "$KOS_QEMU_ACCEL" "$build_root"
