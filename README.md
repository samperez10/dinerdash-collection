# Diner Dash Collection

Native ARM64 Android collection of six classic **Diner Dash** PC games (2004–2010), statically recompiled and packaged behind a unified Jetpack Compose launcher.

> No copyrighted game binaries, scripts, audio, or artwork are stored in this repository. Each title is lifted locally from user-supplied retail files at build time via `prepare.sh`.

## Preview

### Launcher

<p align="center">
  <img src="docs/screenshots/launcher-play.png" alt="Play tab" width="250" />
  <img src="docs/screenshots/launcher-library.png" alt="Library grid" width="250" />
  <img src="docs/screenshots/launcher-settings.png" alt="Settings" width="250" />
</p>

### In-Game Menus

| Diner Dash (2004) | Diner Dash 2 (2006) | Flo on the Go (2006) |
| :---: | :---: | :---: |
| ![Diner Dash](docs/screenshots/menu-dd1.jpg) | ![Diner Dash 2](docs/screenshots/menu-dd2.jpg) | ![Flo on the Go](docs/screenshots/menu-dd3.jpg) |

| Hometown Hero (2007) | Diner Dash 5: BOOM! (2010) | Flo Through Time (2008) |
| :---: | :---: | :---: |
| ![Hometown Hero](docs/screenshots/menu-dd4.jpg) | ![Diner Dash 5](docs/screenshots/menu-dd5.jpg) | ![Flo Through Time](docs/screenshots/menu-dd6.jpg) |

## Included Games

| # | Title | Year | Original Engine | Cheats |
| :-: | --- | :-: | --- | --- |
| 1 | **Diner Dash** | 2004 | Macromedia Director | Freeze Patience, Turbo Flo, Instant Cook, 2x Score, Win Level, Unlock All |
| 2 | **Diner Dash 2: Restaurant Rescue** | 2006 | PlayFirst Playground | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Unlock All |
| 3 | **Diner Dash 3: Flo on the Go** | 2006 | PlayFirst Playground | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Unlock All |
| 4 | **Diner Dash 4: Hometown Hero** | 2007 | PlayFirst Playground 5.0 | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Win Level, Unlock Closet |
| 5 | **Diner Dash 5: BOOM!** | 2010 | PlayFirst Playground 5.0 | Freeze Patience, Turbo Flo, Instant Cook, 2x Score, Unlock All, Win Level, Add $10,000 Cash |
| 6 | **Diner Dash: Flo Through Time** | 2008 | PlayFirst Playground 5.0 | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Win Level, Unlock Closet |

## Highlights

- **Unified Launcher:** Material 3 launcher with System/Light/Dark themes, floating pill navigation (`Play`, `Library`, `Settings`), playtime tracking, and retail-extracted game icons.
- **Touch-First Controls:** Automatic soft keyboard (IME) on profile name fields, optional finger-offset customer dragging (`Lift dragged customers`), hidden desktop cursor, `4:3` / `Fill` scaling, and `Keep screen awake`.
- **In-Game Quick Menu:** Auto-hiding edge handle for display mode, cursor visibility, instant audio mute, exit to launcher, and opt-in per-game cheats (hidden unless **Enable cheats** is turned on in Settings).
- **Save Backup & Restore:** Persistent saves per title with one-tap Export, Import, and confirmed Reset from Settings or each game's options sheet.

## Repository Layout

```text
├── CMakeLists.txt            # Android NDK build for libdinerdash.so .. libdinerdash6.so
├── prepare.sh                # Lifts all 6 games, stages assets, and builds app/game icons into ignored inputs/
├── tools/build_game_icons.py # Generates per-game tiles and the collection adaptive icon from retail assets
├── app/                      # Android launcher, settings, save manager, and DD2..DD6 activities
└── games/
    ├── dd1/                  # Diner Dash (2004) Lingo lifter, Director runtime, and host tests
    └── dd2/ .. dd6/          # PlayFirst x86->C lifters, shared Win32/DDraw7/D3D9/DSound runtime, JNI, and CTests
```

## Building Locally

Requires Python 3.11+ (`pillow`, `pefile`, `capstone`), CMake 3.22+, Ninja, JDK 17, Gradle 8.5, and Android SDK/NDK `26.1.10909125`.

```sh
# 1. Lift all 6 retail copies and stage build inputs
bash prepare.sh /path/to/dd1 /path/to/dd2/gamefiles /path/to/dd3 /path/to/dd4 /path/to/dd5 /path/to/dd6

# 2. Build the ARM64 Android APK
gradle :app:assembleDebug
```

## Credits

- **Ported by:** xnote12
- **Original games:** Gamelab / PlayFirst
