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
