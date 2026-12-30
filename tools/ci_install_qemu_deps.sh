#!/usr/bin/env bash
# Package setup shared by Ubuntu 24.04 GitHub Actions jobs.
set -euo pipefail
export LC_ALL=C DEBIAN_FRONTEND=noninteractive

# Test the capabilities actually used by the build, not just package names.
have() {
    local tool
    for tool in "$@"; do command -v "$tool" >/dev/null 2>&1 || return 1; done
}

compiler_ok() {
    have gcc g++ cc make ld as ar nm objcopy strip readelf || return 1
    printf '#include <stdio.h>\nint main(void){return 0;}\n' |
        gcc -std=c11 -x c - -o "$scratch/host-c" &&
    printf '#include <string>\nint main(){return std::string("KOs").size()!=3;}\n' |
        g++ -std=c++17 -x c++ - -o "$scratch/host-cxx" &&
    "$scratch/host-c" && "$scratch/host-cxx"
}

elf32() {
    readelf -h "$1" | grep -q 'Class:.*ELF32' &&
    readelf -h "$1" | grep -q 'Machine:.*Intel 80386'
}

freestanding_ok() {
    printf '#include <stdint.h>\nvoid _start(void){volatile uint32_t v=1;(void)v;}\n' |
        gcc -m32 -march=i386 -ffreestanding -fno-stack-protector -nostdlib -no-pie \
            -Wl,-e,_start -x c - -o "$scratch/i386-c" &&
    printf '#include <stdint.h>\nextern "C" void _start(){volatile uint32_t v=1;(void)v;}\n' |
        g++ -m32 -march=i386 -ffreestanding -fno-stack-protector -nostdlib -no-pie \
            -fno-exceptions -fno-rtti -Wl,-e,_start -x c++ - -o "$scratch/i386-cxx" &&
    elf32 "$scratch/i386-c" && elf32 "$scratch/i386-cxx"
}

# The TLS lab alone links 32-bit libgcc, unlike the freestanding kernel/apps.
tls_libgcc_ok() {
    have gcc readelf || return 1
    printf '#include <stdint.h>\nvolatile uint64_t a=42,b=7,c; void _start(void){c=a/b;}\n' |
        gcc -m32 -march=i386 -ffreestanding -fno-stack-protector -nostdlib -no-pie \
            -Wl,-e,_start -x c - -lgcc -o "$scratch/i386-tls" &&
    elf32 "$scratch/i386-tls"
}
ccache_ok() { have ccache && ccache --version >/dev/null; }
curl_ok() { have curl && [[ -s /etc/ssl/certs/ca-certificates.crt ]] && curl --version >/dev/null; }
openssl_ok() { have openssl && openssl version >/dev/null; }
cmake_ok() {
    local version
    have cmake || return 1
    version=$(cmake --version | sed -n '1s/^cmake version //p')
    [[ -n "$version" && "$(printf '%s\n' 3.16 "$version" | sort -V | head -n1)" == 3.16 ]]
}
grub_ok() {
    have grub-mkrescue grub-file &&
    [[ -r /usr/lib/grub/i386-pc/modinfo.sh ]] &&
    grub-mkrescue --version >/dev/null
}
# x86-64 UEFI image and its OVMF boot test (#382)
efi_ok() {
    [[ -r /usr/lib/grub/x86_64-efi/modinfo.sh && -r /usr/lib/grub/x86_64-efi/multiboot2.mod ]] &&
    [[ -r /usr/share/OVMF/OVMF_CODE_4M.fd || -r /usr/share/OVMF/OVMF_CODE.fd ]]
}
fat_ok() { have mformat mcopy mmd mdel mdir mtype mattrib; }
dosfat_ok() { have mkfs.fat fsck.fat; }
qemu_ok() { have qemu-system-i386 && qemu-system-i386 --version >/dev/null; }
python_ok() { have python3 && python3 -c 'import sys; assert sys.version_info >= (3, 10)' ; }

need() {
    local probe=$1
    shift
    if "$probe" >/dev/null 2>&1; then
        printf 'KOS_APT_PROBE %s reuse\n' "$probe"
    else
        printf 'KOS_APT_PROBE %s missing\n' "$probe"
        packages+=("$@")
    fi
}

select_packages() {
    packages=()
    if compiler_ok >/dev/null 2>&1; then
        printf 'KOS_APT_PROBE compiler_ok reuse\n'
        # A normal x86_64 GCC can often build freestanding ELF32 without
        # installing 32-bit Linux libc or libstdc++.
        need freestanding_ok gcc-multilib g++-multilib
    else
        printf 'KOS_APT_PROBE compiler_ok missing\n'
        packages+=(build-essential)
    fi
    if [[ "$profile" == tls ]]; then
        need tls_libgcc_ok gcc-multilib
        need curl_ok curl ca-certificates
        need openssl_ok openssl
    fi
    if [[ "${KOS_CI_CCACHE:-0}" == 1 ]]; then need ccache_ok ccache; fi
    need cmake_ok cmake
    need grub_ok grub-common grub-pc-bin
    need efi_ok grub-efi-amd64-bin ovmf
    if ! have xorriso || ! xorriso -version >/dev/null 2>&1; then packages+=(xorriso); fi
    need fat_ok mtools
    need dosfat_ok dosfstools
    need python_ok python3
    need qemu_ok qemu-system-x86
    if ! have ip; then packages+=(iproute2); fi
    if ! have unshare setpriv; then packages+=(util-linux); fi
    if (("${#packages[@]}")); then
        # Deduplicate while preserving the explicit package request order.
        mapfile -t packages < <(printf '%s\n' "${packages[@]}" | awk '!seen[$0]++')
    fi
}

verify_tools() {
    local probe
    for probe in compiler_ok freestanding_ok cmake_ok grub_ok efi_ok fat_ok dosfat_ok qemu_ok python_ok; do
        if ! "$probe" >/dev/null 2>&1; then
            printf 'KOS_APT_FAILURE phase=verify probe=%s\n' "$probe" >&2
            return 1
        fi
    done
    if ! have xorriso ip unshare setpriv || ! xorriso -version >/dev/null 2>&1; then
        printf 'KOS_APT_FAILURE phase=verify probe=command\n' >&2
        return 1
    fi
    if [[ "$profile" == tls ]]; then
        if ! tls_libgcc_ok >/dev/null 2>&1; then
            printf 'KOS_APT_FAILURE phase=verify probe=tls_libgcc_ok\n' >&2
            return 1
        fi
        if ! curl_ok >/dev/null 2>&1 || ! openssl_ok >/dev/null 2>&1; then
            printf 'KOS_APT_FAILURE phase=verify probe=tls_host_tools\n' >&2
            return 1
        fi
    fi
    printf 'KOS_APT_VERIFY profile=%s pass\n' "$profile"
}

# Change only known Ubuntu archive URIs, never the security stanza, suites,
# components or Signed-By. Temporary deb822 file; no changes to /etc/apt.
# Ubuntu's primary archive and official country mirrors:
# https://ubuntu.com/project/docs/release-team/mirrors/
make_fallback() {
    local source=$1 dest=$2
    # Read each deb822 stanza as a record. If it contains a security suite
    # (including a combined archive/security stanza), leave it intact.
    awk 'BEGIN{RS=""; ORS="\n\n"}
      /(^|\n)Suites:[^\n]*-security([[:space:]]|$)/ {print; next}
      {n=split($0,lines,"\n"); for(i=1;i<=n;i++){
        if(lines[i] ~ /^URIs:[[:space:]]+https?:\/\/azure\.archive\.ubuntu\.com\/ubuntu\/?[[:space:]]*$/)
          sub(/azure\.archive\.ubuntu\.com/,"archive.ubuntu.com",lines[i])
        else if(lines[i] ~ /^URIs:[[:space:]]+https?:\/\/archive\.ubuntu\.com\/ubuntu\/?[[:space:]]*$/)
          sub(/archive\.ubuntu\.com/,"us.archive.ubuntu.com",lines[i])
        printf "%s%s",lines[i],i==n?"\n\n":"\n"
      }}' "$source" > "$dest"
    # Whitespace normalization alone is not a fallback.
    [[ "$(grep '^URIs:' "$source")" != "$(grep '^URIs:' "$dest")" ]] || return 1
    ! cmp -s "$source" "$dest"
}

apt_call() {
    local limit=$1 phase=$2 source=$3
    shift 3
    local opts=(
        -o "Dir::Etc::sourcelist=$source" -o Dir::Etc::sourceparts=-
        -o Acquire::Retries=1 -o Acquire::http::Timeout=15 -o Acquire::https::Timeout=15
        -o Acquire::AllowInsecureRepositories=false -o Acquire::AllowDowngradeToInsecureRepositories=false
        -o APT::Get::AllowUnauthenticated=false -o APT::Get::Allow-Remove-Essential=false
        -o "Dir::Cache::archives=$archives" -o APT::Keep-Downloaded-Packages=true
    )
    local start=$SECONDS rc=0
    printf 'KOS_APT_STAGE %s start\n' "$phase"
    if ((limit > 0)); then
        "${elevate[@]}" timeout --kill-after=5 "$limit" apt-get "${opts[@]}" "$@" || rc=$?
    else
        # No network or retry during dpkg. Never kill a live dpkg transaction
        # with a download timeout or pretend its failure was a mirror outage.
        "${elevate[@]}" apt-get "${opts[@]}" "$@" || rc=$?
    fi
    printf 'KOS_APT_STAGE %s end elapsed_s=%s rc=%s\n' "$phase" "$((SECONDS-start))" "$rc"
    return "$rc"
}

# Restored archives never bypass the freshly authenticated APT indexes.
# A clean direct installation can run on a minimal Ubuntu without Python.
# CI cache/prepare mode always has Python available on the hosted runner.
authenticate_cache() {
    local source=$1
    shift
    if [[ -z "${KOS_APT_CACHE:-}" ]]; then return 0; fi
    python3 -B "$(dirname "${BASH_SOURCE[0]}")/ci_dependency_cache.py" authenticate \
        --archives "$archives" --source "$source" "$@"
}

download_packages() {
    local source=$1 fallback=$2 attempt rc=0
    for attempt in 1 2; do
        printf 'KOS_APT_ATTEMPT %s mirror=%s\n' "$attempt" "$([[ "$source" == "$fallback" ]] && echo fallback || echo primary)"
        if apt_call 90 update "$source" -o APT::Update::Error-Mode=any update &&
           authenticate_cache "$source" &&
           apt_call 180 download "$source" install -y --no-install-recommends --no-remove --download-only "${packages[@]}" &&
           authenticate_cache "$source" --strict; then
            chosen_source=$source
            return 0
        else
            rc=$?
        fi
        printf 'KOS_APT_FAILURE phase=download_or_update attempt=%s rc=%s\n' "$attempt" "$rc" >&2
        if ((attempt == 1)); then
            sleep 5
            if [[ -n "$fallback" ]]; then source=$fallback; fi
        fi
    done
    return "$rc"
}

main() {
    profile=${1:-base}
    local mode=${2:-install}
    case "$profile" in base|tls) ;; *) echo 'Usage: ci_install_qemu_deps.sh [base|tls] [install|prepare|plan]' >&2; return 2 ;; esac
    case "$mode" in install|prepare|plan) ;; *) return 2 ;; esac
    if [[ "$mode" == prepare && -z "${KOS_APT_CACHE:-}" ]]; then
        echo 'KOS_APT_FAILURE phase=prepare cache_directory_required' >&2; return 2
    fi
    local ubuntu_sources=/etc/apt/sources.list.d/ubuntu.sources fallback= rc=0
    scratch=$(mktemp -d)
    trap 'rm -rf -- "$scratch"' EXIT
    chmod 755 "$scratch"
    elevate=()
    if ((EUID != 0)); then elevate=(sudo); fi
    archives=${KOS_APT_CACHE:-"$scratch/archives"}
    mkdir -p "$archives/partial"
    select_packages
    printf 'KOS_APT_PLAN profile=%s requested=%d\n' "$profile" "${#packages[@]}"
    if [[ "$mode" == plan ]]; then return 0; fi
    if (("${#packages[@]}")); then
        if [[ ! -r "$ubuntu_sources" ]]; then
            echo 'KOS_APT_FAILURE phase=sources missing_ubuntu_sources' >&2
            return 1
        fi
        if make_fallback "$ubuntu_sources" "$scratch/ubuntu.sources"; then
            fallback="$scratch/ubuntu.sources"
        fi
        printf 'KOS_APT_PACKAGES %s\n' "${packages[*]}"
        download_packages "$ubuntu_sources" "$fallback" || rc=$?
        if ((rc)); then
            echo 'KOS_APT_FAILURE phase=infrastructure dependency_download_exhausted' >&2
            return "$rc"
        fi
        # Same authenticated indexes, same package request. Never attempt a
        # second installation if apt/dpkg reports an installation error.
        if [[ "$mode" == install ]]; then
            apt_call 0 install "$chosen_source" install -y --no-install-recommends --no-remove --no-download "${packages[@]}" || rc=$?
            if ((rc)); then
                echo 'KOS_APT_FAILURE phase=install dpkg_or_apt' >&2
                return "$rc"
            fi
        fi
        if [[ -n "${KOS_APT_CACHE:-}" ]]; then
            apt_call 0 autoclean "$chosen_source" autoclean
            "${elevate[@]}" chown -R "$(id -u):$(id -g)" "$archives"
            du -sh "$archives"
        fi
    else
        echo 'KOS_APT_REUSED all required tools; no APT network or installation'
    fi
    if [[ "$mode" == prepare ]]; then
        printf 'KOS_APT_PREPARED profile=%s\n' "$profile"
    else
        verify_tools
    fi
}

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then main "$@"; fi
