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
)
sudo apt-get "${apt_options[@]}" -o APT::Update::Error-Mode=any update
sudo apt-get "${apt_options[@]}" install -y --no-install-recommends \
    build-essential gcc-multilib g++-multilib cmake iproute2 util-linux \
    grub-pc-bin grub-common xorriso mtools dosfstools python3 qemu-system-x86
