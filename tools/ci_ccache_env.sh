#!/usr/bin/env bash
# Called only AFTER setpriv drops privileges. Cache settings are generated
# locally outside the restored cache archive; no compiler or script from cache.
set -euo pipefail
settings=$1
shift
if [[ -f "$settings" ]]; then
    source "$settings"
fi
exec "$@"
