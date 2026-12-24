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

Add `-DDD2_ASSETS="$game/assets"` when configuring CMake to enable the second CTest. Use an absolute path when configuring from a different directory. The workflow downloads the DD2 edition from the private assets-dd2 release and checks its digest.

The host exercises DLL process attach, WinMain startup, the PlayFirst window title, the full strings.xml read and the request for IDirectDraw7. Set DD2_TRACE_IMPORTS=1 for a trace. The host supplies a single-threaded bootstrap environment, queues the two workers without scheduling them, reports no sound driver and holds game logs in temporary files. Its bounded allocation arena is reclaimed on process exit. This test ends before surface creation and requires no display.

## M3 headless display

With DD2_ASSETS configured, dd2_display continues through DirectDraw 7 and Direct3D 7 initialization, PFLib text calibration, texture loading and presentation. It skips uniform black frames and checks the first nonuniform 800×600 frame for red menu text and the blue loading message. To inspect it locally, run the following from games/dd2.

```sh
DD2_CAPTURE="$PWD/build/first.ppm" ctest --test-dir build -R dd2_display -V
```

The software renderer implements the startup subset of 32-bit and indexed 8-bit surfaces, line lists and transformed triangle fans. It uses point sampling and source alpha blending. The initial capture shows text on black. Background artwork, later animation, input, persistence and Android rendering remain unverified. After capturing the first frame the test waits for an 8-bit palette and further presentation. The binding test also exercises the translated MSVC memory copy routine and both zero and nonzero longjmp return values. PFLib restores its guest registers before the host unwinds to the matching active _setjmp3 site. No capture or game data is checked in.
