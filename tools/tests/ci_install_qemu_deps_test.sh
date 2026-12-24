#!/usr/bin/env bash
# No network, root privilege, or real package installations are needed.
set -euo pipefail
source "$(dirname "$0")/../ci_install_qemu_deps.sh"
test_dir=$(mktemp -d)
trap 'rm -rf -- "$test_dir"' EXIT
passed=0
run_test() {
    ( "$1" )
    printf 'PASS %s\n' "$1"
    passed=$((passed+1))
}

check_have_all() {
    have bash
    if have bash kos_missing_tool_458; then return 1; fi
}
check_official_fallback() {
    cat > "$test_dir/source" <<'EOF'
Types: deb
URIs: https://azure.archive.ubuntu.com/ubuntu/
Suites: noble noble-updates
Components: main universe
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg

Types: deb
URIs: http://security.ubuntu.com/ubuntu/
Suites: noble-security
Components: main universe
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF
    make_fallback "$test_dir/source" "$test_dir/fallback"
    grep -Fx 'URIs: https://archive.ubuntu.com/ubuntu/' "$test_dir/fallback"
    grep -Fx 'URIs: http://security.ubuntu.com/ubuntu/' "$test_dir/fallback"
    diff <(grep -v '^URIs:' "$test_dir/source" | sed '/^$/d') <(grep -v '^URIs:' "$test_dir/fallback" | sed '/^$/d')
    make_fallback "$test_dir/fallback" "$test_dir/country"
    grep -Fx 'URIs: https://us.archive.ubuntu.com/ubuntu/' "$test_dir/country"
}
check_no_unverified_mirror() {
    printf 'Types: deb\nURIs: https://example.invalid/ubuntu\nSuites: noble\nSigned-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n' > "$test_dir/unknown"
    if make_fallback "$test_dir/unknown" "$test_dir/unknown-out"; then return 1; fi
    printf 'Types: deb\nURIs: http://archive.ubuntu.com/ubuntu/\nSuites: noble noble-security\n' > "$test_dir/combined"
    if make_fallback "$test_dir/combined" "$test_dir/combined-out"; then return 1; fi
}
fake_probes() {
    compiler_ok() { return 0; }
    freestanding_ok() { return 0; }
    tls_libgcc_ok() { return 0; }
    curl_ok() { return 0; }
    openssl_ok() { return 0; }
    ccache_ok() { return 0; }
    cmake_ok() { return 0; }
    grub_ok() { return 0; }
    fat_ok() { return 0; }
    dosfat_ok() { return 0; }
    qemu_ok() { return 0; }
    python_ok() { return 0; }
    have() { return 0; }
    xorriso() { return 0; }
}
check_reuse_and_profiles() {
    fake_probes
    profile=base
    tls_libgcc_ok() { return 1; }
    select_packages
    [[ "${#packages[@]}" == 0 ]]
    profile=tls
    select_packages
    [[ "${packages[*]}" == gcc-multilib ]]
    curl_ok() { return 1; }
    openssl_ok() { return 1; }
    select_packages
    [[ "${packages[*]}" == "gcc-multilib curl ca-certificates openssl" ]]
    curl_ok() { return 0; }
    openssl_ok() { return 0; }
    freestanding_ok() { return 1; }
    select_packages
    [[ "${packages[*]}" == 'gcc-multilib g++-multilib' ]]
    profile=base
    compiler_ok() { return 1; }
    select_packages
    [[ "${packages[*]}" == build-essential ]]
}
check_optional_ccache() {
    fake_probes
    profile=base
    ccache_ok() { return 1; }
    KOS_CI_CCACHE=1
    select_packages
    [[ "${packages[*]}" == ccache ]]
    KOS_CI_CCACHE=0
    select_packages
    [[ "${#packages[@]}" == 0 ]]
}
check_partial_install() {
    fake_probes
    fat_ok() { return 1; }
    qemu_ok() { return 1; }
    profile=base
    select_packages
    [[ "${packages[*]}" == 'mtools qemu-system-x86' ]]
}
check_transient_primary() {
    local calls=0 sleeps=0
    packages=(mtools)
    apt_call() {
        calls=$((calls+1))
        case $calls in
            1) [[ "$1 $2 $3" == '90 update primary' ]] || return 99; return 100 ;;
            2) [[ "$1 $2 $3" == '90 update fallback' ]] ;;
            3) [[ "$1 $2 $3" == '180 download fallback' ]] && [[ "$*" == *--download-only* ]] ;;
            *) return 99 ;;
        esac
    }
    sleep() { [[ "$1" == 5 ]]; sleeps=$((sleeps+1)); }
    download_packages primary fallback
    [[ "$chosen_source" == fallback && "$calls" == 3 && "$sleeps" == 1 ]]
}
check_slow_download_exhaustion() {
    local calls=0 sleeps=0
    packages=(mtools)
    apt_call() {
        calls=$((calls+1))
        if [[ "$2" == update ]]; then return 0; fi
        [[ "$1" == 180 && "$2" == download ]] || return 99
        return 124
    }
    sleep() { sleeps=$((sleeps+1)); }
    local rc=0
    download_packages primary '' || rc=$?
    [[ "$rc" == 124 && "$calls" == 4 && "$sleeps" == 1 ]]
}
check_real_timeout_and_apt_options() {
    mkdir -p "$test_dir/bin" "$test_dir/cache"
    cat > "$test_dir/bin/apt-get" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$@" > "$CAPTURE"
sleep 60
EOF
    chmod +x "$test_dir/bin/apt-get"
    export PATH="$test_dir/bin:$PATH" CAPTURE="$test_dir/args"
    elevate=()
    archives="$test_dir/cache"
    local start=$SECONDS rc=0
    apt_call 1 download "$test_dir/source" install --download-only mtools || rc=$?
    [[ "$rc" == 124 && "$((SECONDS-start))" -lt 8 ]]
    grep -Fx 'Acquire::AllowInsecureRepositories=false' "$CAPTURE"
    grep -Fx 'APT::Get::AllowUnauthenticated=false' "$CAPTURE"
    grep -Fx 'Dir::Etc::sourceparts=-' "$CAPTURE"
    grep -Fx -- '--download-only' "$CAPTURE"
}
check_no_dpkg_retry() {
    fake_probes
    fat_ok() { return 1; }
    download_packages() { chosen_source=$1; printf 'download\n' >> "$test_dir/install-calls"; }
    apt_call() {
        [[ "$1 $2" == '0 install' && "$*" == *--no-download* ]] || return 99
        printf 'install\n' >> "$test_dir/install-calls"
        return 100
    }
    verify_tools() { printf 'verify\n' >> "$test_dir/install-calls"; return 0; }
    if main base; then return 1; fi
    [[ "$(cat "$test_dir/install-calls")" == $'download\ninstall' ]]
}
check_postinstall_failure() {
    fake_probes
    freestanding_ok() { return 1; }
    profile=base
    if verify_tools; then return 1; fi
}

for t in check_have_all check_official_fallback check_no_unverified_mirror check_reuse_and_profiles check_optional_ccache check_partial_install check_transient_primary check_slow_download_exhaustion check_real_timeout_and_apt_options check_no_dpkg_retry check_postinstall_failure; do
    run_test "$t"
done
printf 'APT dependency tests: %s/11 PASS\n' "$passed"
