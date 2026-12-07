# poe-re

Injected overlay for Path of Exile (`poe-inproc.dll`), loaded with `poe-load`:
flask and skill automation, an area map, and auto-play (explores an area,
fighting and looting on the way).

- `src/host` — DLL lifetime, DXGI/MinHook, scanner, Present / Area_Tick trampolines
- `src/app` — the `Sim`: reads the game into a tick's input, runs the `Core`,
  publishes the snapshot (threads meet here)
- `src/game` — in-process reads, AOBs, offsets, game function calls
- `src/sim` — the `Core` (the tick: automators, auto-play, resume, what goes to
  the event log) and everything under it; no game in it
- `src/model`, `src/base` — what the game is read into (snapshots, `Controls`),
  and the event log and its JSON lines; no game in them either
- `src/ui` — ImGui panel, map, world overlay, settings
- `tests` — `sim-test`: the planner, the automators, and auto-play whole,
  playing in a world of its own (`tests/toy_world.hpp`), without the game
- `tools` — `poe_mem.py` (read the running game), route planning and rendering,
  the event log (`events.py`) and what it shows of the game (`beliefs.sh`)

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
tools/deploy.sh beliefs        # what we hold the game to do, measured from the last session
tools/deploy.sh pull           # the event log and layouts back into the repo
tools/beliefs.sh               # the same measuring here, over the log pulled back
```

Everything in `sim-test` (and `explore-plan-cli`, `belief-check`) is the
`poe-core` library (`src/{model,base,sim}`), which has nothing of Windows in it
(the build fails when it includes `game/`, `host/`, `ui/` or `app/`) and also
builds with any C++20 compiler: the `native` CMake preset
(`build-native/`), which `tools/test.sh` uses. There the auto-play suite also
explores every layout in `layouts/`.

### Does the toy world play like the game?

Auto-play is developed against the toy world, so the toy world has to do what
the game does. Three pieces keep it honest:

- **Beliefs** (`include/sim/beliefs.hpp`): every claim about what the game does
  with a click or a cast that auto-play goes by, said once, with how we know
  and what relies on it. The Sim and the toy world take their numbers from
  there; the toy world models nothing else.
- **Frames** (`include/sim/frame_log.hpp`): while auto-play is on, every tick
  goes to the event log as it was: what auto-play was given and every call the
  tick handed the game (auto-play's, the flasks' and skills', the UI's). (Enough to play the tick again: `tests/frame_log_test.cpp`.)
- **`belief-check`** (`include/sim/belief_check.hpp`) measures each belief from
  frames: how long until a cast showed, how far from an item the player was
  when it went, whether a swing with a move handed over still landed. In
  `sim-test` it reads the toy world's frames (the toy world does as believed,
  and a toy world made to differ is told); `tools/deploy.sh beliefs` reads the
  game's. Its report says for each belief whether it held, was contradicted
  (with the times in the log) or was never put to the test.

So after playing a session with auto-play on: `tools/deploy.sh beliefs`. A
belief the game contradicts is corrected in `beliefs.hpp` (and the toy world
with it), or better, learned by its part as it plays (`sim/learned.hpp`).

`poe-load` runs on the guest desktop; starting another one replaces it (the
old one unloads the DLL first). A build is copied in beside the running one as
`poe-load-<hash>.exe` and `poe-inproc-<hash>.dll`, so the switch is one unload
and one load. The new overlay goes on from the event log: in the same area
auto-play runs again as it did, with what it had explored and given up on. F9 starts auto-play, F10 shows the panel, F11
the map, Shift+F11 switches it between a window and a full-screen overlay about
the player, like the game's own map. Either way it is click-through unless Ctrl
is held: then drag pans, the wheel zooms, double-click follows the player again
and Shift+click sends auto-play there (options in the panel's Map tab). Settings are saved in `%APPDATA%\poe-re\imgui.ini`.
