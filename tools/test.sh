#!/usr/bin/env bash
# sim-test built for this machine and run here: no guest, no game.
#
#   tools/test.sh [SUITE...]   build (the `native` preset, build-native/), run
#                              the suites named, or all
#
# The same tests run in the guest, as the overlay is built, with
# `tools/deploy.sh test`.
set -euo pipefail
cd "$(dirname "$0")/.."

log=$(mktemp)
trap 'rm -f "$log"' EXIT
if ! { cmake --preset native && cmake --build --preset native --parallel; } >"$log" 2>&1; then
    cat "$log"
    exit 1
fi
grep -E 'warning:' "$log" || true
exec build-native/sim-test "$@"
