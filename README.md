# poe-re

Injected overlay for Path of Exile (`poe-inproc.dll`), loaded with `poe-load`:
flask and skill automation, an area map, and auto-play (explores an area,
fighting and looting on the way).

- `src/host` — DLL lifetime, DXGI/MinHook, scanner, Present / Area_Tick trampolines
- `src/game` — in-process reads, AOBs, offsets, game function calls
- `src/sim` — the tick: snapshot, automators, auto-play
- `src/ui` — ImGui panel, map, world overlay, settings
- `tests` — `sim-test`, the planner and automators without the game
- `tools` — `poe_mem.py` (read the running game), route planning and rendering

```bash
cmake --preset msvc
cmake --build --preset msvc-release   # or msvc-debug
build/sim-test.exe
```

Run the game, then `build/poe-load.exe`. F9 starts auto-play, F10 shows the
panel, F11 the map. Settings are saved in `%APPDATA%\poe-re\imgui.ini`.
