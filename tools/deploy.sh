#!/bin/bash
# Build on Linux, run in the Windows guest (`win-vm`). The guest mirrors the
# repo at ~/poe-re (build/, tools/, include/game/offsets.hpp, layouts/), so
# paths beside the DLL (build/events) and poe_mem.py's ROOT hold there too.
#
# Usage: tools/deploy.sh [COMMAND] [ARG...]
#
#   load           build, unload a running overlay, copy, load it into the game
#                  (the default; poe-load's console opens on the guest desktop)
#   unload         unload the overlay (stops the running poe-load)
#   test [ARG...]  build and run sim-test in the guest
#   mem ARG...     run tools/poe_mem.py in the guest against the live game
#   py SCRIPT [ARG...]  run a Python script in the guest with tools/ importable
#                  (`from poe_mem import Poe`), for one-off probes
#   events ARG...  run tools/events.py in the guest, over the event log there
#   pull           copy the guest's event log and layouts back into the repo
#   exe [DIR]      copy the game's PathOfExileSteam.exe to DIR (default build/)
#
# CONFIG=Debug selects the debug build (default Release).
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
CONFIG=${CONFIG:-Release}
GUEST_DIR='poe-re'                       # relative to the guest user's home
GAME_EXE='C:/Program Files (x86)/Steam/steamapps/common/Path of Exile/PathOfExileSteam.exe'
TASK='poe-re-load'

build() {
    cmake --preset win64 -Wno-dev >/dev/null
    cmake --build --preset "${CONFIG,,}"
}

# Run PowerShell in the guest from inside the mirrored directory.
guest() { win-vm exec "New-Item -ItemType Directory -Force \$HOME/$GUEST_DIR | Out-Null; Set-Location \$HOME/$GUEST_DIR; $1"; }

copy() {
    guest 'New-Item -ItemType Directory -Force build, tools, include/game, layouts | Out-Null' >/dev/null
    win-vm cp "$ROOT"/build/{poe-inproc.dll,poe-inproc.pdb,poe-load.exe,sim-test.exe,explore-plan-cli.exe} \
        "win:$GUEST_DIR/build/"
    sync_tools
}

PY='uv run --no-project --python 3.13'

sync_tools() {
    win-vm cp "$ROOT"/tools/*.py "win:$GUEST_DIR/tools/" >/dev/null
    win-vm cp "$ROOT/include/game/offsets.hpp" "win:$GUEST_DIR/include/game/" >/dev/null
}

unload() {
    # Only a loader that was deployed before can be running.
    guest 'if (Test-Path build/poe-load.exe) { ./build/poe-load.exe --unload; exit $LASTEXITCODE }'
}

# poe-load on the interactive desktop (elevated), so its console is visible
# and it outlives this SSH session.
load() {
    guest "\$exe = (Resolve-Path build/poe-load.exe).Path
schtasks.exe /create /tn $TASK /tr \"\`\"\$exe\`\"\" /sc ONCE /st 23:59 /ru INTERACTIVE /it /rl HIGHEST /f | Out-Null
if (\$LASTEXITCODE) { exit \$LASTEXITCODE }
schtasks.exe /run /tn $TASK | Out-Null
\$code = \$LASTEXITCODE
schtasks.exe /delete /tn $TASK /f | Out-Null
exit \$code"
}

cmd=${1:-load}
shift || true
case "$cmd" in
    load)   build; unload; copy; load; echo "poe-load started on the guest desktop" ;;
    unload) unload ;;
    test)   build; copy; guest "./build/sim-test.exe $*; exit \$LASTEXITCODE" ;;
    mem)    sync_tools; guest "$PY tools/poe_mem.py $*; exit \$LASTEXITCODE" ;;
    py)     sync_tools; win-vm cp "$1" "win:$GUEST_DIR/build/probe.py" >/dev/null; shift
            guest "\$env:PYTHONPATH='tools'; $PY build/probe.py $*; exit \$LASTEXITCODE" ;;
    events) sync_tools; guest "uv run -q --python 3.13 tools/events.py $*; exit \$LASTEXITCODE" ;;
    pull)   mkdir -p "$ROOT/build/events" "$ROOT/layouts"
            win-vm cp -r "win:$GUEST_DIR/build/events/." "$ROOT/build/events/" || true
            win-vm cp -r "win:$GUEST_DIR/layouts/." "$ROOT/layouts/" || true ;;
    exe)    win-vm cp "win:$GAME_EXE" "${1:-$ROOT/build}/" ;;
    -h|--help|help) sed -n '2,20p' "$0" ;;
    *)      echo "deploy: unknown command: $cmd (try --help)" >&2; exit 2 ;;
esac
