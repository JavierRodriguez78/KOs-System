#!/usr/bin/env bash
# Integration gate for #237: only disposable guests and local reference peers.
set -euo pipefail

src=$(cd -- "$(dirname -- "$0")/.." && pwd)
group=${NET_GROUP:-all}
case "$group" in
    all|driver|transport|ring3|ring3-memory|dns-seeded|dns-app|local-app|e1000-app|client-app|net-app|web-app|passive|ipv4) ;;
    *) printf 'Invalid NET_GROUP: %s\n' "$group" >&2; exit 2 ;;
esac
export KOS_QEMU_ACCEL=tcg PYTHONDONTWRITEBYTECODE=1

# Outside an isolated namespace, enter one or fail closed. CI opens its
# namespace before dropping privileges, so it can also run on hosts that
# restrict unprivileged user namespaces.
if [[ $(ip -o link show | wc -l) != 1 ]] || ! ip link show dev lo >/dev/null 2>&1; then
    exec unshare --user --map-root-user --net bash -c '
        set -e
        ip link set dev lo up
        exec bash "$1"
    ' _ "$src/tools/net_integration_matrix.sh"
fi
if ! ip -o link show up dev lo | grep -q .; then
    echo 'The offline network namespace needs an active loopback interface.' >&2
    exit 2
fi

logs=$(mktemp -d "${TMPDIR:-/tmp}/kos-net-integration.XXXXXX")
printf 'Builds and logs: %s\n' "$logs"
trap 'printf "Network integration failed; see %s\n" "$logs" >&2' ERR

results="$logs/results.tsv"
printf 'profile\tstage\tstatus\texit_code\telapsed_seconds\n' >"$results"
# The report accepts previous successful attempts in this same run/revision,
# never an artifact from a different revision or workflow run.
if [[ -n "${KOS_CI_REVISION:-}${KOS_CI_RUN_ID:-}${KOS_CI_ATTEMPT:-}" ]]; then
    if [[ ! "${KOS_CI_REVISION:-}" =~ ^[0-9a-f]{40}$ ||
          ! "${KOS_CI_RUN_ID:-}" =~ ^[1-9][0-9]{0,15}$ ||
          ! "${KOS_CI_ATTEMPT:-}" =~ ^[1-9][0-9]{0,6}$ ||
          "$(git -C "$src" rev-parse HEAD)" != "$KOS_CI_REVISION" ]]; then
        echo 'NET evidence revision/run identity mismatch' >&2
        exit 2
    fi
    printf '1\t%s\t%s\t%s\t%s\n' "$group" "$KOS_CI_REVISION" "$KOS_CI_RUN_ID" "$KOS_CI_ATTEMPT" >"$logs/identity.tsv"
fi
failures=0
# In local opt-in tests use a unique private invocation identity; hosted
# evidence always has the actual checkout/run/attempt from Actions.
export KOS_IMAGE_RUN_ID="${KOS_IMAGE_RUN_ID:-$(date +%s)}"

stage() {
    local profile=$1 name=$2 limit=$3 started=$SECONDS rc=0 status=pass
    shift 3
    local metric_phase=test logfile="$logs/$profile-$name.log"
    if [[ $name == configure ]]; then metric_phase=configure; fi
    if [[ $1 == c++ || $1 == gcc || $1 == g++ ]]; then
        metric_phase=build
        if [[ " $* " != *" -fsyntax-only "* ]]; then
            set -- python3 -B "$src/tools/ci_compile.py" "$@"
        fi
    fi
    if [[ $1 == cmake && ${2:-} == --build ]]; then
        metric_phase=build_test
        # Separate the image build from the existing CMake test target.
        # TX requires only ISO. All other NET profiles use the disposable
        # FAT seed; the original CMake dependencies still guard test inputs.
        if [[ $name == test ]] && ! grep -Eq '^KOS_CI_PREBUILT_PROFILE:STRING=.+$' "$logs/$profile/CMakeCache.txt"; then
            local -a images=(iso diskimg)
            if [[ $profile == tx ]]; then images=(iso); fi
            if python3 -B "$src/tools/ci_phase.py" build "$profile-build" --limit 3m -- \
                cmake --build "$logs/$profile" --parallel "${JOBS:-4}" --target "${images[@]}" 2>&1 | tee "$logfile"; then
                rc=0
            else
                rc=$?
            fi
        fi
    fi
    if ((rc == 0)) && [[ "$profile" == ipv4-1vcpu && "$name" == test && "${KOS_CI_REUSE_IMAGES:-0}" != 0 ]]; then
        # Seal the clean image before the first guest boots; its harness
        # already makes a private writable copy for each test.
        if python3 -B "$src/tools/ci_phase.py" evidence image-seal --limit 2m -- \
            python3 -B "$src/tools/ci_image_bundle.py" seal --profile normal \
                --build-dir "$logs/$profile" --bundle "$logs/ipv4-immutable" 2>&1 | tee -a "$logfile"; then
            rc=0
        else
            rc=$?
        fi
    fi
    if ((rc == 0)); then
        if python3 -B "$src/tools/ci_phase.py" "$metric_phase" "$profile-$name" --limit "$limit" -- "$@" 2>&1 | tee -a "$logfile"; then
            rc=0
        else
            rc=$?
        fi
    fi
    if ((rc == 0)) && [[ "$name" == test && "${KOS_CI_REUSE_IMAGES:-0}" != 0 ]]; then
        local -a verify=()
        case "$profile" in
            ipv4-1vcpu) verify=(verify-produced --bundle "$logs/ipv4-immutable");;
            ipv4-4vcpu) verify=(verify-local);;
        esac
        if ((${#verify[@]})); then
            if python3 -B "$src/tools/ci_phase.py" evidence image-postcheck --limit 2m -- \
                python3 -B "$src/tools/ci_image_bundle.py" "${verify[@]}" --profile normal \
                --build-dir "$logs/$profile" 2>&1 | tee -a "$logfile"; then
                rc=0
            else
                rc=$?
            fi
        fi
    fi
    if ((rc)); then status=fail; fi
    printf '%s\t%s\t%s\t%s\t%s\n' "$profile" "$name" "$status" "$rc" \
        "$((SECONDS-started))" >>"$results" || exit 1
    return "$rc"
}

run() {
    local profile=$1
    shift
    local -a targets=()
    while [[ $# -gt 0 && $1 != -* ]]; do targets+=("$1"); shift; done
    printf '\n== %s ==\n' "$profile"
    if ! stage "$profile" configure 2m cmake -S "$src" -B "$logs/$profile" "$@"; then
        failures=$((failures+1))
        return 0
    fi
    if ! stage "$profile" test 8m cmake --build "$logs/$profile" \
        --parallel "${JOBS:-4}" --target "${targets[@]}"; then
        failures=$((failures+1))
    fi
}

# Some fixtures choose their own 1/4-vCPU runs. The shared Ring 3 harness
# defaults to both when no override is set; normal tests below set it explicitly.
unset KOS_QEMU_CPUS
if [[ $group == all || $group == driver ]]; then
    run tx e1000-tx-test -DKOS_E1000_TX_TEST=ON
    run rx e1000-rx-test -DKOS_E1000_RX_TEST=ON
    run recovery e1000-recovery-test -DKOS_E1000_RECOVERY_TEST=ON
fi
if [[ $group == all || $group == transport ]]; then
    run client tcp-lwip-test -DKOS_TCP_LWIP=ON -DKOS_TCP_LWIP_TEST=ON
    run client-memory tcp-lwip-memory-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_LWIP_TEST=ON -DKOS_TCP_MEMORY_TEST=ON
    run server tcp-server-ipv4-test tcp-ss-inventory-test \
        -DKOS_TCP_LWIP=ON -DKOS_TCP_SERVER_TEST=ON -DKOS_TCP_SS_TEST=ON
fi
if [[ $group == all || $group == ring3 ]]; then
    if ! stage user-grants test 1m c++ -std=c++17 -Wall -Wextra -Werror -fsyntax-only \
        -I "$src/kernel/include" "$src/tools/tests/user_network_grant_test.cpp"; then
        failures=$((failures+1))
    fi
    run user-tcp ring3-browser-tcp-test ring3-tcp-live-exit-test ring3-tcp-gui-progress-test \
        -DKOS_TCP_LWIP=ON -DKOS_TCP_MAILBOX_TEST=ON -DKOS_RING3_TCP_TEST=ON
    # Keep the read-only ss selector out of the regular TCP probe image.
    run user-outgoing-ss tcp-user-ss-inventory-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_RING3_TCP_TEST=ON -DKOS_TCP_SS_TEST=ON
    run user-dns ring3-browser-dns-test ring3-dns-gui-progress-test -DKOS_RING3_DNS_TEST=ON
fi
if [[ $group == all || $group == dns-seeded ]]; then
    if ! stage dns-wire configure 1m c++ -std=c++17 -Wall -Wextra -Werror \
        -fsanitize=address,undefined -no-pie -I "$src/kernel/include" \
        "$src/tools/tests/dns_wire_identity_test.cpp" -o "$logs/dns-wire"; then
        failures=$((failures+1))
    elif ! stage dns-wire test 1m "$logs/dns-wire"; then
        failures=$((failures+1))
    fi
    run user-dns-seeded ring3-browser-dns-test -DKOS_RING3_DNS_TEST=ON -DKOS_RING3_DNS_SEEDED_TEST=ON
fi
if [[ $group == all || $group == dns-app ]]; then
    run user-dns-app ring3-dns-app-test -DKOS_USER_DNS_PRIVATE=ON
fi
if [[ $group == all || $group == local-app ]]; then
    if ! stage local-grants test 1m c++ -std=c++17 -Wall -Wextra -Werror -fsyntax-only \
        -I "$src/kernel/include" "$src/tools/tests/user_network_grant_test.cpp"; then
        failures=$((failures+1))
    fi
    run tcp-local-app ring3-tcp-local-app-test -DKOS_TCP_LWIP=ON -DKOS_USER_TCP_LOCAL=ON
fi
if [[ $group == all || $group == net-app ]]; then
    if ! stage combined-grants test 1m c++ -std=c++17 -Wall -Wextra -Werror -fsyntax-only \
        -I "$src/kernel/include" "$src/tools/tests/user_network_grant_test.cpp"; then
        failures=$((failures+1))
    fi
    run combined-net-app ring3-net-app-test -DKOS_TCP_LWIP=ON -DKOS_USER_NET_PRIVATE=ON
fi
if [[ $group == all || $group == web-app ]]; then
    if ! stage web-egress-policy test 1m c++ -std=c++17 -Wall -Wextra -Werror -fsyntax-only \
        -I "$src/kernel/include" "$src/tools/tests/web_egress_test.cpp"; then
        failures=$((failures+1))
    fi
    before=$failures
    run web-net-app ring3-net-web-test -DKOS_TCP_LWIP=ON -DKOS_USER_NET_WEB=ON
    if [[ $failures == "$before" ]]; then
        if ! stage web-net-app gui 8m cmake --build "$logs/web-net-app" \
            --parallel "${JOBS:-4}" --target ring3-tcp-web-gui-test; then
            failures=$((failures+1))
        fi
    fi
fi
if [[ $group == all || $group == client-app ]]; then
    if ! stage client-policy configure 1m c++ -std=c++17 -Wall -Wextra -Werror -I "$src/kernel/include" "$src/tools/tests/private_tcp_client_test.cpp" -o "$logs/client-policy"; then
        failures=$((failures+1))
    elif ! stage client-policy test 1m "$logs/client-policy"; then
        failures=$((failures+1))
    fi
    run tcp-client-app ring3-tcp-client-app-test -DKOS_TCP_LWIP=ON -DKOS_USER_TCP_CLIENT=ON
fi
if [[ $group == all || $group == e1000-app ]]; then
    run tcp-e1000-app ring3-tcp-e1000-app-test -DKOS_TCP_LWIP=ON -DKOS_USER_TCP_E1000=ON
fi
# The synthetic kernel owner and the actual Ring 3 owner require separate images.
if [[ $group == all || $group == passive ]]; then
    run passive-mailbox tcp-passive-mailbox-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON
    run passive-ring3 ring3-tcp-passive-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON \
        -DKOS_RING3_TCP_TEST=ON -DKOS_RING3_PASSIVE_TEST=ON
    # Guest-only loopback uses its own image and boots without an emulated NIC.
    run passive-loopback ring3-tcp-loopback-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON \
        -DKOS_RING3_TCP_TEST=ON -DKOS_RING3_PASSIVE_TEST=ON -DKOS_RING3_LOOPBACK_TEST=ON
    # The full local pair replaces the in-kernel reference client.
    run passive-local-pair ring3-tcp-loopback-pair-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON \
        -DKOS_RING3_TCP_TEST=ON -DKOS_RING3_PASSIVE_TEST=ON \
        -DKOS_RING3_LOOPBACK_TEST=ON -DKOS_RING3_LOOPBACK_PAIR_TEST=ON
    # Enabling ss changes the image and replaces the passive test target.
    run passive-incoming-ss tcp-incoming-ss-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON \
        -DKOS_RING3_TCP_TEST=ON -DKOS_RING3_PASSIVE_TEST=ON -DKOS_TCP_SS_TEST=ON
fi
if [[ $group == all || $group == ring3-memory ]]; then
    if ! stage mailbox-memory configure 1m c++ -std=c++17 -Wall -Wextra -Werror \
        -fsanitize=address,undefined -no-pie -I "$src/kernel/include" \
        "$src/tools/tests/user_tcp_mailbox_test.cpp" -o "$logs/mailbox-memory"; then
        failures=$((failures+1))
    elif ! stage mailbox-memory test 1m "$logs/mailbox-memory"; then
        failures=$((failures+1))
    fi
    run passive-local-memory ring3-tcp-loopback-pair-memory-test -DKOS_TCP_LWIP=ON \
        -DKOS_TCP_MAILBOX_TEST=ON -DKOS_TCP_PASSIVE_TEST=ON \
        -DKOS_RING3_TCP_TEST=ON -DKOS_RING3_PASSIVE_TEST=ON \
        -DKOS_RING3_LOOPBACK_TEST=ON -DKOS_RING3_LOOPBACK_PAIR_TEST=ON -DKOS_RING3_TCP_MEMORY_TEST=ON
fi
if [[ $group == all || $group == ipv4 ]]; then
    KOS_QEMU_CPUS=1 run ipv4-1vcpu ring3-net-test ring3-ping-test ring3-traceroute-test
    if [[ "${KOS_CI_REUSE_IMAGES:-0}" != 0 ]]; then
        if ! stage ipv4-4vcpu configure 2m python3 -B "$src/tools/ci_image_bundle.py" consume \
            --profile normal --bundle "$logs/ipv4-immutable" --build-dir "$logs/ipv4-4vcpu"; then
            failures=$((failures+1))
        elif ! KOS_QEMU_CPUS=4 stage ipv4-4vcpu test 8m cmake --build "$logs/ipv4-4vcpu" \
                --parallel "${JOBS:-4}" --target ring3-net-test ring3-ping-test ring3-traceroute-test; then
            failures=$((failures+1))
        fi
    else
        KOS_QEMU_CPUS=4 run ipv4-4vcpu ring3-net-test ring3-ping-test ring3-traceroute-test
    fi
fi
if (( failures )); then
    printf '\nNetwork integration failed (%s): %s profile(s). Results: %s\n' \
        "$group" "$failures" "$results" >&2
    exit 1
fi
printf '\nOffline network integration passed (%s, QEMU TCG). Logs: %s\n' "$group" "$logs"
