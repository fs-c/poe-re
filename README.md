# poe-re

Injected overlay for Path of Exile (`poe-inproc.dll`), loaded with `poe-load`.

- `src/host` — DLL lifetime, DXGI/MinHook, scanner, Present / Area_Tick trampolines
- `src/game` — in-process reads, AOB, offsets, game function calls
- `src/sim` — snapshot, automators, tick
- `src/ui` — ImGui HUD and settings

```bash
cmake --preset msvc
cmake --build --preset msvc-release   # or msvc-debug
```

Run the game, then `build/poe-load.exe`.
