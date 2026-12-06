#!/bin/bash
# Build on Linux, run in the Windows guest (`win-vm`). The guest mirrors the
# repo at ~/poe-re (build/, tools/, include/game/offsets.hpp, layouts/), so
# paths beside the DLL (build/events) and poe_mem.py's ROOT hold there too.
#
# Usage: tools/deploy.sh [COMMAND] [ARG...]
#
#   load           build, copy, switch the game over to this build, and wait
#                  until it ticks (the default; poe-load's console opens on the
#                  guest desktop). A reload goes on where the last overlay left
#                  off (the event log). Exit 0 once the new overlay ticks.
#   status         how the overlay in the game is doing (poe-load --status)
#   unload         unload the overlay (stops the running poe-load)
#   test [ARG...]  build and run sim-test in the guest
#   mem ARG...     run tools/poe_mem.py in the guest against the live game
#   py SCRIPT [ARG...]  run a Python script in the guest with tools/ importable
#                  (`from poe_mem import Poe`), for one-off probes
#   events ARG...  run tools/events.py in the guest, over the event log there
#   beliefs [ARG...]  build and run belief-check in the guest, over the event
#                  log there: what we hold the game to do, measured from the
#                  frames of the newest session (tools/beliefs.sh does the
#                  same here, over a log pulled back). Exit 1 when a belief
#                  is contradicted
#   pull           copy the guest's event log and layouts back into the repo
#   exe [DIR]      copy the game's PathOfExileSteam.exe to DIR (default build/)
#
# A build is copied as build/poe-load-<hash>.exe and poe-inproc-<hash>.dll
# (<hash> of their bytes), beside the one running: switching over is then one
# unload and one load, by the new loader. load, unload and test take a lock, so
# deploys from several worktrees queue up rather than interleave.
#
# CONFIG=Debug selects the debug build (default Release).
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
CONFIG=${CONFIG:-Release}
GUEST_DIR='poe-re'                       # relative to the guest user's home
GAME_EXE='C:/Program Files (x86)/Steam/steamapps/common/Path of Exile/PathOfExileSteam.exe'
TASK='poe-re-load'
LOCK="${XDG_RUNTIME_DIR:-/tmp}/poe-re-deploy.lock"
# Builds kept in the guest besides the running one.
KEEP=3
# Seconds `load` waits for the new overlay to tick.
READY_S=${READY_S:-60}

build() {
    cmake --preset win64 -Wno-dev >/dev/null
    cmake --build --preset "${CONFIG,,}"
}

lock() {
    exec 9>"$LOCK"
    if ! flock -n 9; then
        echo "deploy: waiting for another deploy (lock $LOCK)" >&2
        flock 9
    fi
}

# Run PowerShell in the guest from inside the mirrored directory.
guest() { win-vm exec "New-Item -ItemType Directory -Force \$HOME/$GUEST_DIR | Out-Null; Set-Location \$HOME/$GUEST_DIR; $1"; }

PY='uv run --no-project --python 3.13'

sync_tools() {
    win-vm cp "$ROOT"/tools/*.py "win:$GUEST_DIR/tools/" >/dev/null
    win-vm cp "$ROOT/include/game/offsets.hpp" "win:$GUEST_DIR/include/game/" >/dev/null
}

# The build's name: a hash of the loader and the DLL.
build_hash() { cat "$ROOT"/build/{poe-load.exe,poe-inproc.dll} | sha256sum | cut -c1-10; }

# The newest loader in the guest ($l, or none). Only one of a hash has
# --status (an older poe-load.exe would take it for a load); any one unloads.
newest_loader() {
    echo "\$l = Get-ChildItem build/$1 -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1"
}

# Copies the build in under its hash, while the old one still runs.
stage() {
    local h=$1
    guest 'New-Item -ItemType Directory -Force build/incoming, tools, include/game, layouts | Out-Null' >/dev/null
    win-vm cp "$ROOT"/build/{poe-load.exe,poe-inproc.dll,poe-inproc.pdb,explore-plan-cli.exe} \
        "win:$GUEST_DIR/build/incoming/" >/dev/null
    sync_tools
    guest "Move-Item -Force build/incoming/explore-plan-cli.exe build/
foreach (\$f in 'poe-load.exe', 'poe-inproc.dll', 'poe-inproc.pdb') {
    \$to = 'build/' + (\$f -replace '\.', '-$h.')
    if (Test-Path \$to) { Remove-Item build/incoming/\$f } else { Move-Item build/incoming/\$f \$to }
}" >/dev/null
}

# Starts the build's loader on the interactive desktop (elevated), so its
# console is visible and it outlives this SSH session; it unloads the running
# overlay first. Then the old builds go, but the ones in use stay.
switch() {
    local h=$1
    guest "\$exe = (Resolve-Path build/poe-load-$h.exe).Path
schtasks.exe /create /tn $TASK /tr \"\`\"\$exe\`\"\" /sc ONCE /st 23:59 /ru INTERACTIVE /it /rl HIGHEST /f | Out-Null
if (\$LASTEXITCODE) { exit \$LASTEXITCODE }
schtasks.exe /run /tn $TASK | Out-Null
\$code = \$LASTEXITCODE
schtasks.exe /delete /tn $TASK /f | Out-Null
Get-ChildItem build/poe-load-*.exe | Sort-Object LastWriteTime -Descending | Select-Object -Skip $((KEEP + 1)) | ForEach-Object {
    \$old = \$_.BaseName -replace '^poe-load-', ''
    Remove-Item build/poe-load-\$old.exe, build/poe-inproc-\$old.dll, build/poe-inproc-\$old.pdb -ErrorAction SilentlyContinue
}
exit \$code" >/dev/null
}

# Waits until the overlay of build <hash> ticks, or fails, or READY_S passes.
wait_ready() {
    local h=$1
    guest "\$end = (Get-Date).AddSeconds($READY_S)
do {
    \$line = & build/poe-load-$h.exe --status; \$code = \$LASTEXITCODE
    \$ours = \$line -match 'file=poe-inproc-$h\.dll'
    if (\$ours -and \$code -le 1) { break }
    Start-Sleep -Milliseconds 250
} while ((Get-Date) -lt \$end)
\$line
if (-not \$ours) { 'deploy: the new overlay did not come up (still the old one, or none)'; exit 1 }
exit \$code"
}

status() { guest "$(newest_loader 'poe-load-*.exe'); if (-not \$l) { 'status=none'; exit 3 }; & \$l.FullName --status; exit \$LASTEXITCODE"; }

unload() { guest "$(newest_loader 'poe-load*.exe'); if (\$l) { & \$l.FullName --unload; exit \$LASTEXITCODE }"; }

load() {
    local h
    h=$(build_hash)
    stage "$h"
    switch "$h"
    echo "poe-load-$h started on the guest desktop"
    wait_ready "$h"
}

run_test() {
    local h
    h=$(sha256sum "$ROOT/build/sim-test.exe" | cut -c1-10)
    win-vm cp "$ROOT/build/sim-test.exe" "win:$GUEST_DIR/build/sim-test-$h.exe" >/dev/null
    guest "./build/sim-test-$h.exe $*; \$code = \$LASTEXITCODE; Remove-Item build/sim-test-$h.exe; exit \$code"
}

run_beliefs() {
    local h
    h=$(sha256sum "$ROOT/build/belief-check.exe" | cut -c1-10)
    win-vm cp "$ROOT/build/belief-check.exe" "win:$GUEST_DIR/build/belief-check-$h.exe" >/dev/null
    guest "./build/belief-check-$h.exe --dir build/events $*; \$code = \$LASTEXITCODE; Remove-Item build/belief-check-$h.exe; exit \$code"
}

cmd=${1:-load}
shift || true
case "$cmd" in
    load)   build; lock; load ;;
    status) status ;;
    unload) lock; unload ;;
    test)   build; lock; run_test "$@" ;;
    mem)    sync_tools; guest "$PY tools/poe_mem.py $*; exit \$LASTEXITCODE" ;;
    py)     sync_tools; win-vm cp "$1" "win:$GUEST_DIR/build/probe.py" >/dev/null; shift
            guest "\$env:PYTHONPATH='tools'; $PY build/probe.py $*; exit \$LASTEXITCODE" ;;
    events) sync_tools; guest "uv run -q --python 3.13 tools/events.py $*; exit \$LASTEXITCODE" ;;
    beliefs) build; run_beliefs "$@" ;;
    pull)   mkdir -p "$ROOT/build/events" "$ROOT/layouts"
            win-vm cp -r "win:$GUEST_DIR/build/events/." "$ROOT/build/events/" || true
            win-vm cp -r "win:$GUEST_DIR/layouts/." "$ROOT/layouts/" || true ;;
    exe)    win-vm cp "win:$GAME_EXE" "${1:-$ROOT/build}/" ;;
    -h|--help|help) sed -n '2,32p' "$0" ;;
    *)      echo "deploy: unknown command: $cmd (try --help)" >&2; exit 2 ;;
esac
