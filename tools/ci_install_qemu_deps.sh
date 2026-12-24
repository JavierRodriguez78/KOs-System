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
    -o Acquire::Retries=3
    -o Acquire::http::Timeout=30
    -o Acquire::https::Timeout=30
)
# KOS_APT_CACHE (set by .github/actions/qemu-deps) keeps the downloaded
# .deb files in a directory that actions/cache saves and restores.
if [[ -n "${KOS_APT_CACHE:-}" ]]; then
    mkdir -p "$KOS_APT_CACHE/partial"
    apt_options+=(-o "Dir::Cache::archives=$KOS_APT_CACHE" -o APT::Keep-Downloaded-Packages=true)
fi
# A stalled mirror must fail fast and be retried, not consume the job timeout.
retry() {
    local attempt
    for attempt in 1 2 3; do
        if timeout 300 "$@"; then
            return 0
        fi
        printf 'Attempt %d failed: %s\n' "$attempt" "$*" >&2
        sleep $((attempt * 5))
    done
    return 1
}
retry sudo apt-get "${apt_options[@]}" -o APT::Update::Error-Mode=any update
retry sudo apt-get "${apt_options[@]}" install -y --no-install-recommends \
    build-essential gcc-multilib g++-multilib cmake iproute2 util-linux \
    grub-pc-bin grub-common xorriso mtools dosfstools python3 qemu-system-x86
if [[ -n "${KOS_APT_CACHE:-}" ]]; then
    # Drop packages the archive no longer offers, and hand the files back to
    # the runner user so actions/cache can read them.
    sudo apt-get "${apt_options[@]}" autoclean
    sudo chown -R "$(id -u):$(id -g)" "$KOS_APT_CACHE"
    du -sh "$KOS_APT_CACHE"
fi
