# Diner Dash Collection

Native ARM64 Android collection of statically recompiled classic **Diner Dash** PC titles, packaged behind a unified Jetpack Compose launcher and shared touch-first runtime.

No proprietary game binaries, scripts, audio, or artwork are stored in this repository. Each supported game is lifted from a user-supplied retail copy via `prepare.sh` at build time.

---

## Collection Roadmap

| # | Title | Year | Original Engine | Status | Notes |
| :-: | --- | :-: | --- | --- | --- |
| 1 | **Diner Dash** | 2004 | Macromedia Director (Lingo) | **Playable** | Full 50-level Career & Endless, audio, saves, quick-menu cheats |
| 2 | **Diner Dash 2: Restaurant Rescue** | 2006 | PlayFirst Playground (`dinerdash2.exe` + `pflib.dll`) | **Playable** | Static x86→C recompilation, DirectDraw/D3D7 blitter, DirectSound 7 Ogg mixer, `prefs.dat` saves, touch drag-lift & IME |
| 3 | **Diner Dash: Flo on the Go** | 2006 | PlayFirst Playground (single EXE) | **Playable** | Static x86→C recompilation (5,108 functions, 1,146 SIMD checks), shared PlayFirst DDraw/D3D7/DSound7 runtime, Flo's Closet, saves, touch drag-lift & auto-IME |
| 4 | **Diner Dash: Hometown Hero** | 2007 | PlayFirst Playground 5.0 (single EXE, D3D9 + Lua 5.1) | **Playable** | Static x86→C recompilation (43,962 functions, 4,389 SIMD checks), PG50 D3D9 software renderer, Win32 Fibers, cooperative workers, DirectSound 8, `prefsdb.dat` MetaKit saves, Flo's Closet & Gourmet DLC |
| 5 | **Diner Dash 5: BOOM!** | 2010 | PlayFirst Playground 5.0 (single EXE, DDraw7/D3D7 + Lua 5.0.2) | **Playable** | Static x86→C recompilation (26,545 functions, 4,233 SIMD checks), D3D7 `LVERTEX` + `DrawIndexedPrimitive`, DirectSound 8, `prefsdb.dat` MetaKit saves, `assets.pfp` streaming, touch drag-lift & auto-IME |
| 6 | **Diner Dash: Flo Through Time** | 2008 | PlayFirst Playground (single EXE, DDraw7/D3D7 + Lua 5.1) | **Playable** | Static x86→C recompilation (22,530 functions, 4,233 SIMD checks), shared PlayFirst DDraw7/D3D7/DSound7 runtime, `prefs.dat` saves, Flo's Closet, Time Map, `assets.pfp` streaming, touch drag-lift & auto-IME |

---

## Android Features

- **Diner Booth Launcher:** Custom Jetpack Compose Material 3 theme (Warm Porcelain light & Warm Espresso dark modes, Cherry Red accent, WCAG AA+ contrast, system reduced-motion support) with a floating pill navigation dock (`Play`, `Library`, `Settings`).
- **Authentic Game Identity:** Official PlayFirst Flo adaptive launcher icon on a ruby-red diner diamond starburst plus authentic retail-extracted per-game artwork built at prepare time for all 6 playable titles (`tools/build_game_icons.py`).
- **Capability-Driven Quick Menu:** Shared auto-hiding right-edge `FloatingMenuOverlay` across titles — Display mode (`Fill` / `4:3`), `Hide mouse cursor`, `Drag lift offset`, and per-title cheat capabilities where supported. Automatic soft-keyboard (IME) handling on name entry fields across all 6 titles.
- **Saves & Backup:** Per-game save tracking (`lunchprefs.pref`, `prefs.dat`, `prefsdb.dat`) with Storage Access Framework Export, Import/Restore, and confirmed Reset right from Settings or each game's options sheet.

---

## Repository Layout

```text
├── CMakeLists.txt                   # Unified Android NDK CMake (libdinerdash.so .. libdinerdash6.so)
├── prepare.sh                       # Lifts all 6 games, stages assets & builds authentic port + launcher icons into ignored inputs/
├── tools/build_game_icons.py        # Composites authentic 512x512 game tiles + Flo adaptive collection icon at build time
├── app/                             # Android collection app (Launcher, DD2..DD6 activities, Diner Booth theme, icons)
└── games/
    ├── dd1/                         # Diner Dash (2004) Lingo lifter, Director runtime, host tests & cheats
    ├── dd2/                         # Diner Dash 2 (2006) x86->C lifter, shared PlayFirst Win32/DDraw7/DSound7 runtime, JNI & CTest suite
    ├── dd3/                         # Diner Dash 3: Flo on the Go (2006) x86->C lifter, dispatch, JNI & CTest suite
    ├── dd4/                         # Diner Dash 4: Hometown Hero (2007) x86->C lifter, Playground 5.0 (D3D9/Fibers/Win32W/DSound8) runtime, JNI & CTest suite
    ├── dd5/                         # Diner Dash 5: BOOM! (2010) x86->C lifter, dispatch, JNI & CTest suite
    └── dd6/                         # Diner Dash: Flo Through Time (2008) x86->C lifter, dispatch, JNI & CTest suite
```

---

## Building Locally

Requires Python 3.11+ (`pillow`, `pefile`, `capstone`), CMake 3.22+, Ninja, JDK 17, Gradle 8.5, and Android SDK/NDK `26.1.10909125`.

```sh
# 1. Lift binaries, stage assets, and generate authentic per-game icons into ignored inputs/
bash prepare.sh /path/to/dd1/game /path/to/dd2/gamefiles /path/to/dd3/gamefiles /path/to/dd4/gamefiles /path/to/dd5/gamefiles /path/to/dd6/gamefiles

# 2. Assemble the Android ARM64 APK
gradle :app:assembleDebug
```

### Running Host Verification Tests

```sh
# Diner Dash 2 (bindings, boot, display, Level 1 gameplay, save persistence, DirectSound audio, SIMD)
cd games/dd2
python3 tools/lift.py /path/to/dd2/gamefiles -o generated
python3 tools/check_bindings.py /path/to/dd2/gamefiles --dispatch generated/dll/recomp_dispatch.c
python3 tests/compare_simd.py generated
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DDD2_ASSETS=/path/to/dd2/gamefiles/assets
cmake --build build
ctest --test-dir build --output-on-failure
```

See [games/dd2/README.md](games/dd2/README.md) for detailed DD2 lifter and milestone documentation.
