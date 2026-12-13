#!/bin/sh
# Fails if the given objects need symbols programs cannot link: KOs programs
# are linked without libgcc, so no 64-bit division/modulo helpers and no
# software floating point.
undefined=$(nm -u "$@" | grep -E '__(u?div|u?mod)di3|__[a-z]+[sdx]f[0-9]?$' || true)
if [ -n "$undefined" ]; then
    echo "libgfx3d needs helpers programs do not have:" >&2
    echo "$undefined" >&2
    exit 1
fi
echo "libgfx3d: no libgcc or float helpers needed"
