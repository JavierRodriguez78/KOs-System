#!/usr/bin/env bash
# Never let test-only ELF/media payloads into a normal kernel image.
set -euo pipefail
if [[ $# != 1 ]]; then
    echo "Usage: $0 <kernel ELF>" >&2
    exit 2
fi
# Check nm's exit independently, so a missing/unreadable image cannot
# accidentally pass as an empty successful result. No nested shell quoting.
symbols=$(nm -- "$1")
if [[ -z "$symbols" ]]; then
    echo "Cannot verify a kernel without symbols" >&2
    exit 1
fi
if grep -E 'kos_media_user_begin|kos_ring3_elf_begin|queue_desktop' <<<"$symbols"; then
    echo "Test-only images must not be embedded in the normal ISO" >&2
    exit 1
else
    rc=$?
    [[ $rc == 1 ]] || exit "$rc"
fi
echo "Normal image contains no test-only payload symbols: PASS"
