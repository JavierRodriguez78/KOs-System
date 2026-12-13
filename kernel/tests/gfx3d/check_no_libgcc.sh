#!/bin/sh
# Fails if the libgfx3d objects given need any symbol from outside the
# library: KOs programs are linked without libgcc (no 64-bit division or
# software floating point helpers) and without a libc (no memcpy/memset the
# compiler might call).
defined=$(nm --defined-only "$@" | awk 'NF == 3 { print $3 }' | sort -u)
# _GLOBAL_OFFSET_TABLE_ is made by the linker, as for every program
missing=$(nm -u "$@" | awk 'NF == 2 && $2 != "_GLOBAL_OFFSET_TABLE_" { print $2 }' | sort -u | while read -r sym; do
    echo "$defined" | grep -qx "$sym" || echo "$sym"
done)
if [ -n "$missing" ]; then
    echo "libgfx3d needs symbols programs do not have:" >&2
    echo "$missing" >&2
    exit 1
fi
echo "libgfx3d: self-contained (no libgcc, libc or float helpers needed)"
