# Restaurant Rescue compatibility audit

Run from the collection root with Python 3.11+, pefile and a local gamefiles directory.

```sh
game='../diner dash/games/Diner Dash 2/gamefiles'
mkdir -p inputs
python3 games/dd2/tools/evaluate.py "$game"
python3 games/dd2/tools/check_bindings.py "$game" --out inputs/dd2-bindings.json
```

The first command pins both retail images by SHA-256. The second writes the import map. Keep the map under the ignored inputs directory. Of 299 PFLib imports, 297 are code symbols at 285 distinct addresses. The remaining two point to data (TMessage vtable and TEvent escape key).

## Optional local translator check

The probe requires llvm-objdump and these pinned checkouts. For a new checkout, run the following once.

```sh
git clone https://github.com/eurocondes/dinerdash2-recomp.git inputs/dd2-ref
git -C inputs/dd2-ref checkout --detach a2a05a60c034f605872f40910c2fa2b57dc2a92a
git -C inputs/dd2-ref submodule update --init recomp-kit
```

```sh
python3 games/dd2/tools/evaluate.py "$game" --reference inputs/dd2-ref
```

The probe uses recomp-kit f46e5e9e0a31bd7cf9cff1293aa40ad4cb051eec, replaces the exporter's macOS objdump path in a temporary copy and seeds discovery from this edition. It discards all temporary listings and translations. A strict error triggers a diagnostic retry to measure coverage. The command exits nonzero on any strict failure.

| Module | Exported listings | Strict unresolved dispatches | Diagnostic functions | Unmodelled sites |
| --- | ---: | ---: | ---: | ---: |
| dinerdash2.exe | 1,723 | 3 | 1,782 | 3 |
| pflib.dll | 4,096 | 35 | 5,441 | 375 |

Both entry points and all required function addresses appeared in the diagnostic tables. Strict and diagnostic counts describe separate runs. Diagnostic translation can substitute traps. No code was executed by this check.

## M1 decision

Use the independent DD2 import map and local lifter as the starting point. Compare against the pinned kit for module loading, DirectDraw 7 and DirectSound ordinal 1. Treat the Eurocondes DD2 project as a local reference. Its [license](https://github.com/eurocondes/dinerdash2-recomp/blob/main/LICENSE.md) restricts third-party redistribution of game-bearing outputs. Its macOS host uses AppKit, Metal and AudioToolbox. The kit's optional FFmpeg build targets Android API 29 while the collection supports API 24.

Keep the EXE and DLL dispatch tables separate, bind the two data addresses directly, and test startup at the local PFLib entry 0x1009f226. Validate internal transfers and SIMD reachability before trusting a generated build. The reference edition has a different PFLib layout. Its addresses, game hooks and audio patches are edition-specific.

## M1 host build

Run from games/dd2 on a little-endian host with a C11 compiler, CMake, Ninja and Python 3.11 or later. The test harness links all generated translation units. It uses the two staged guest memory images and calls PFLib through DD2's actual imports.

```sh
python3 -m pip install -r requirements.txt
game='../../../diner dash/games/Diner Dash 2/gamefiles'
python3 tools/lift.py "$game" -o generated
python3 tools/check_bindings.py "$game" --dispatch generated/dll/recomp_dispatch.c
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j3
ctest --test-dir build --output-on-failure
python3 tests/compare_simd.py generated
```

The DD2 lifter and scalar helpers derive from chromadrome-android commit cc756d7. Discovery includes every imported PFLib code target. Each module has its own import wrappers, dispatch table and mapped image. The host initializes the Windows import slots with their own addresses so that indirect calls enter the corresponding wrapper. Unknown operations fail the test.

The SIMD differential check compiles the emitted statements with the host compiler, executes one instruction at a time in Unicorn, and compares general registers, flags, XMM lanes and scratch memory. Its three input sets cover the pinned build's vector sites. Floating-point exception flags, extended x87 precision and instruction history remain outside its coverage.

## M2 initialization fixture

Add `-DDD2_ASSETS="$game/assets"` when configuring CMake to enable both asset-backed tests. Use an absolute path when configuring from a different directory. The workflow downloads the DD2 edition from the private assets-dd2 release and checks its digest.

The host exercises DLL process attach, WinMain startup, the PlayFirst window title, the full strings.xml read and the request for IDirectDraw7. Set DD2_TRACE_IMPORTS=1 for a trace. The host supplies a single-threaded bootstrap environment, queues the two workers without scheduling them, reports no sound driver and holds game logs in temporary files. Its bounded allocation arena is reclaimed on process exit. This test ends before surface creation and requires no display.

## M3 headless display and main menu

With DD2_ASSETS configured, dd2_display runs the lifted EXE and DLL through DirectDraw 7 and Direct3D 7 initialization, text calibration, texture loading, the publisher splash and the illustrated loading screen. The test checks the right edge for cropped artwork and waits for the light loading panel to disappear after the pinned edition reads 2,888,630 asset bytes. These are visual regression checks. They do not verify that menu controls respond.

To save both frames locally, run this from games/dd2.

```sh
DD2_CAPTURE="$PWD/build/loading.ppm" DD2_MENU_CAPTURE="$PWD/build/menu.ppm" ctest --test-dir build -R dd2_display -V
```

The software renderer handles 32-bit and indexed 8-bit surfaces, line lists and transformed triangle fans. D3DX needs texture metadata, correctly pitched source rows and DDCAPS2_WIDESURFACES for textures wider than the display. The renderer uses point sampling and source alpha blending. The guest heap recycles freed blocks by size class and the renderer reuses released pixel buffers. Both arenas are bounded.

The binding test exercises the translated MSVC memory copy routine, zero and nonzero longjmp return values, heap growth, failed reallocations and block reuse. PFLib restores guest registers before the host unwinds to the matching active _setjmp3 site.

## M4 interactive input, saves, and gameplay

With `DD2_ASSETS` configured, `dd2_playtest` and `dd2_save_persistence` exercise the full interactive Win32 message queue (`PeekMessageA`, `DispatchMessageA`, `MsgWaitForMultipleObjects`), writable save-directory mapping (`prefs.dat`), `version.dll` reporting retail version `1.0.0.228`, palette slot recycling, and the fast axis-aligned quad blitter.

- `dd2_playtest` navigates Options, Credits, How To Play (pages 1–2), High Scores, Story Mode, profile creation (`FLO`), intro comics (pages 1–2), DinerTown restaurant map, Level 1 intro, Level 1 live gameplay (dragging and seating a customer group at a table), and the Pause dialog, verifying `prefs.dat` is written.
- `dd2_save_persistence` boots a second process against the same save directory to confirm `FLO` persists across restarts (passing `dinerdash2.exe`'s version check), opens Choose Player, Endless Shift restaurant selection, Choose Difficulty, and the Quit confirmation modal.

## M5 DirectSound 7 software audio mixer

`runtime/audio.c` implements `IDirectSound`, `IDirectSoundBuffer`, and `IDirectSoundNotify` COM vtables backed by a mutex-protected stereo 44.1 kHz PCM mixer with linear resampling, DirectSound millibel volume/pan attenuation, and cooperative single-threaded streaming Vorbis refill (`dd2_audio_tick` pumping `sub_10048d40`). `dd2_audio` verifies non-zero decoded menu music and button click SFX across both ring-buffer halves as well as clean pause muting.

## M6–M7 Android native runtime and collection integration

`games/dd2/android/` builds `libdinerdash2.so` (`dd2_android_jni.cpp`) alongside DD1's `libdinerdash.so` via the root `CMakeLists.txt`. `DD2Activity` runs DD2 in immersive landscape with EGL+GLES2 presentation (4:3 or Fill), `AAssetManager`-backed asset reads, `miniaudio` audio output, touch drag-lift, soft-keyboard IME support, and the capability-driven shared `FloatingMenuOverlay` (`Capabilities.DD2`). `prepare.sh` stages both DD1 and DD2 assets and generates launcher artwork into the ignored `inputs/` directory. No captures or game data are checked in.
