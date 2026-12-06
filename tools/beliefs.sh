#!/usr/bin/env bash
# What we hold the game to do (include/sim/beliefs.hpp), measured from a
# session played in the game: builds belief-check for this machine and runs it
# over the event log's frames. No guest, no game: the log is the one
# `tools/deploy.sh pull` copied back (build/events).
#
#   tools/beliefs.sh [--dir DIR] [--session PREFIX | --all]   measure
#   tools/beliefs.sh --list                                   the registry
#
# Exit 0 when no belief is contradicted, 1 when one is (it says which, what
# goes by it, and when in the log), 2 when there are no frames to read.
set -euo pipefail
cd "$(dirname "$0")/.."

log=$(mktemp)
trap 'rm -f "$log"' EXIT
if ! { cmake --preset native && cmake --build --preset native --parallel --target belief-check; } >"$log" 2>&1; then
    cat "$log"
    exit 1
fi
exec build-native/belief-check "$@"
