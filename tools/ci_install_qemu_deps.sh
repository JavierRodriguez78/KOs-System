#!/usr/bin/env bash
# Package setup shared by the Ubuntu 24.04 GitHub Actions jobs.
set -euo pipefail

ubuntu_sources=/etc/apt/sources.list.d/ubuntu.sources
if [[ ! -r "$ubuntu_sources" ]]; then
    printf 'Ubuntu APT sources not found: %s\n' "$ubuntu_sources" >&2
    exit 1
fi

# Use the runner's signed Ubuntu archive, updates and security sources.
# Ignore unrelated third-party feeds without modifying /etc/apt.
apt_options=(
    -o "Dir::Etc::sourcelist=$ubuntu_sources"
    -o Dir::Etc::sourceparts=-
    -o Acquire::Retries=5
    -o Acquire::http::Timeout=30
    -o Acquire::https::Timeout=30
)
# Bound each attempt so a stalled mirror cannot consume the whole job timeout.
retry() {
    local attempt
    for attempt in 1 2 3; do
        if timeout 600 "$@"; then
            return 0
        fi
        printf 'Attempt %d failed: %s\n' "$attempt" "$*" >&2
        sleep 5
    done
    return 1
}

retry sudo apt-get "${apt_options[@]}" -o APT::Update::Error-Mode=any update
retry sudo apt-get "${apt_options[@]}" install -y --no-install-recommends \
    build-essential gcc-multilib g++-multilib cmake iproute2 util-linux \
    grub-pc-bin grub-common xorriso mtools dosfstools python3 qemu-system-x86
