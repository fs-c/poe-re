# poe-re

Injected overlay for Path of Exile (`poe-inproc.dll`), loaded with `poe-load`:
flask and skill automation, an area map, and auto-play (explores an area,
fighting and looting on the way).

- `src/host` — DLL lifetime, DXGI/MinHook, scanner, Present / Area_Tick trampolines
- `src/game` — in-process reads, AOBs, offsets, game function calls
- `src/sim` — the tick: snapshot, automators, auto-play (`AutoPlay`: no game in it)
- `src/ui` — ImGui panel, map, world overlay, settings
- `tests` — `sim-test`: the planner, the automators, and auto-play whole,
  playing in a world of its own (`tests/toy_world.hpp`), without the game
- `tools` — `poe_mem.py` (read the running game), route planning and rendering

Built on Linux with clang-cl and lld-link against an `xwin splat` of the MSVC
CRT and Windows SDK (`~/.local/share/xwin`, or `XWIN_DIR`); the game runs in a
Windows guest reached with `win-vm`. `tools/deploy.sh` builds, copies to the
guest (`~/poe-re`) and runs there:

```bash
tools/test.sh                  # sim-test built for this machine and run here (seconds)
tools/test.sh auto_play        # only that suite
tools/deploy.sh test           # the same tests as the overlay is built, in the guest
tools/deploy.sh                # build, switch the game over to it, wait until it ticks
tools/deploy.sh status         # how the overlay in the game is doing
tools/deploy.sh unload
tools/deploy.sh mem roots      # tools/poe_mem.py against the live game
tools/deploy.sh events range   # tools/events.py over the event log in the guest
tools/deploy.sh pull           # the event log and layouts back into the repo
```

Everything in `sim-test` (and `explore-plan-cli`) has nothing of Windows in it
and also builds with any C++20 compiler: the `native` CMake preset
(`build-native/`), which `tools/test.sh` uses. There the auto-play suite also
explores every layout in `layouts/`.

`poe-load` runs on the guest desktop; starting another one replaces it (the
old one unloads the DLL first). A build is copied in beside the running one as
`poe-load-<hash>.exe` and `poe-inproc-<hash>.dll`, so the switch is one unload
and one load. The new overlay goes on from the event log: in the same area
auto-play runs again as it did, with what it had explored and given up on. F9 starts auto-play, F10 shows the panel, F11
the map, Shift+F11 switches it between a window and a full-screen overlay about
the player, like the game's own map. Either way it is click-through unless Ctrl
is held: then drag pans, the wheel zooms, double-click follows the player again
and Shift+click sends auto-play there (options in the panel's Map tab). Settings are saved in `%APPDATA%\poe-re\imgui.ini`.
