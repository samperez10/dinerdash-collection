# Diner Dash Collection — Native Android Port (ARM64)

<p align="center">
  <a href="https://github.com/samperez10/dinerdash-collection/releases/tag/latest-apk"><img src="https://img.shields.io/badge/Download-Latest%20APK-C62828?style=flat-square&logo=android&logoColor=white" alt="Download Latest APK" /></a>
  <img src="https://img.shields.io/badge/Platform-Android%20ARM64-3DDC84?style=flat-square&logo=android&logoColor=white" alt="Android ARM64" />
  <img src="https://img.shields.io/badge/Games-6%20Classic%20Titles-455A64?style=flat-square" alt="6 Classic Diner Dash Games" />
  <img src="https://img.shields.io/badge/Engine-Native%20Static%20Recomp-1E88E5?style=flat-square" alt="Native Static Recompilation" />
  <img src="https://img.shields.io/badge/Offline-No%20Emulator-2E7D32?style=flat-square" alt="Offline, No Emulator Required" />
</p>

Play six classic **Diner Dash** PC time-management games (**Diner Dash**, **Diner Dash 2: Restaurant Rescue**, **Diner Dash 3: Flo on the Go**, **Diner Dash 4: Hometown Hero**, **Diner Dash 5: BOOM!**, and **Diner Dash: Flo Through Time**) natively and offline on **Android (ARM64)** — statically recompiled with no Windows emulator required, packaged behind a unified launcher.

> No copyrighted game binaries, scripts, audio, or artwork are stored in this repository. Each title is lifted locally from user-supplied retail PC files at build time via `prepare.sh`.

## Download

- **Latest Release:** [Diner Dash Collection (`latest-apk`)](https://github.com/samperez10/dinerdash-collection/releases/tag/latest-apk)
- **Direct APK (ARM64):** [dinerdash-collection-arm64.apk](https://github.com/samperez10/dinerdash-collection/releases/download/latest-apk/dinerdash-collection-arm64.apk)

Requires an **ARM64 (64-bit) Android** device (Android 7.0+).

## Preview

### Android Launcher

<p align="center">
  <img src="docs/screenshots/launcher-play.png" alt="Diner Dash Collection Android launcher Play tab" width="250" />
  <img src="docs/screenshots/launcher-library.png" alt="Diner Dash Collection Android launcher Library grid showing all 6 games" width="250" />
  <img src="docs/screenshots/launcher-settings.png" alt="Diner Dash Collection Android Settings screen" width="250" />
</p>

### In-Game Menus

| Diner Dash (2004) | Diner Dash 2: Restaurant Rescue (2006) | Diner Dash 3: Flo on the Go (2006) |
| :---: | :---: | :---: |
| ![Diner Dash (2004) main menu on Android](docs/screenshots/menu-dd1.jpg) | ![Diner Dash 2: Restaurant Rescue main menu on Android](docs/screenshots/menu-dd2.jpg) | ![Diner Dash 3: Flo on the Go main menu on Android](docs/screenshots/menu-dd3.jpg) |

| Diner Dash 4: Hometown Hero (2007) | Diner Dash 5: BOOM! (2010) | Diner Dash: Flo Through Time (2008) |
| :---: | :---: | :---: |
| ![Diner Dash 4: Hometown Hero main menu on Android](docs/screenshots/menu-dd4.jpg) | ![Diner Dash 5: BOOM! Collector's Edition main menu on Android](docs/screenshots/menu-dd5.jpg) | ![Diner Dash: Flo Through Time main menu on Android](docs/screenshots/menu-dd6.jpg) |

## Included Diner Dash Games (2004–2010)

| # | Title | Year | Original Engine | Cheats |
| :-: | --- | :-: | --- | --- |
| 1 | **Diner Dash** | 2004 | Macromedia Director | Freeze Patience, Turbo Flo, Instant Cook, 2x Score, Win Level, Unlock All |
| 2 | **Diner Dash 2: Restaurant Rescue** | 2006 | PlayFirst Playground | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Unlock All |
| 3 | **Diner Dash 3: Flo on the Go** | 2006 | PlayFirst Playground | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Unlock All |
| 4 | **Diner Dash 4: Hometown Hero** | 2007 | PlayFirst Playground 5.0 | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Win Level, Unlock Closet |
| 5 | **Diner Dash 5: BOOM!** | 2010 | PlayFirst Playground 5.0 | Freeze Patience, Turbo Flo, Instant Cook, 2x Score, Unlock All, Win Level, Add $10,000 Cash |
| 6 | **Diner Dash: Flo Through Time** | 2008 | PlayFirst Playground 5.0 | Freeze Patience, Turbo Flo, Instant Cook, Instant Refills, 2x Score, Win Level, Unlock Closet |

## Features

- **Unified Launcher:** Light, dark, and system themes, floating pill navigation (`Play`, `Library`, `Settings`), playtime tracking, and retail-extracted game icons.
- **Touch-First Controls:** Automatic Android soft keyboard (IME) on profile name fields, optional finger-offset customer dragging (`Lift dragged customers`), hidden desktop cursor, `4:3` / `Fill` scaling, and `Keep screen awake`.
- **In-Game Quick Menu:** Auto-hiding edge handle for display mode, cursor visibility, instant audio mute, exit to launcher, and opt-in per-game cheats (hidden unless **Enable cheats** is turned on in Settings).
- **Save Backup & Restore:** Persistent offline saves per game with one-tap Export, Import, and confirmed Reset from Settings or each title's options sheet.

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

## Building from Source

Requires Python 3.11+ (`pillow`, `pefile`, `capstone`), CMake 3.22+, Ninja, JDK 17, Gradle 8.5, and Android SDK/NDK `26.1.10909125`.

```sh
# 1. Lift all 6 retail PC copies and stage build inputs
bash prepare.sh /path/to/dd1 /path/to/dd2/gamefiles /path/to/dd3 /path/to/dd4 /path/to/dd5 /path/to/dd6

# 2. Build the ARM64 Android APK
gradle :app:assembleDebug
```

## Credits

- **Ported by:** xnote12
- **Original games:** Gamelab / PlayFirst
