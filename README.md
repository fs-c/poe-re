# poe-re

Injected overlay for Path of Exile (`poe-inproc.dll`), loaded with `poe-load`.

- `libpoe` (`include/poe`, `src/poe`) — reads and locates game state
- overlay (`include/overlay`, `src/overlay`) — D3D hooks, HUD, game calls
- `src/load.cpp` — injector (external)

```bash
cmake --preset msvc
cmake --build --preset msvc-release   # or msvc-debug
```

Run the game, then `build/poe-load.exe`.
