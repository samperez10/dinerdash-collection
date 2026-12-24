#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
dd1_game=${1:-../dinerdash-recomp/game}
dd2_game=${2:-games/dd2/build/gamefiles}

mkdir -p inputs/assets/game inputs/assets/dd2/exe inputs/assets/dd2/dll

# --- Diner Dash 1 ---
python3 games/dd1/tools/lingo_lift.py "$dd1_game" -o games/dd1/generated --tus 16
python3 games/dd1/tools/extract_assets.py "$dd1_game" --res-out inputs/res --assets-out inputs/assets/game
rm -rf inputs/res/drawable-nodpi

# --- Diner Dash 2: Restaurant Rescue ---
python3 games/dd2/tools/lift.py "$dd2_game" -o games/dd2/generated
cp games/dd2/generated/exe/image.bin inputs/assets/dd2/exe/image.bin
cp games/dd2/generated/dll/image.bin inputs/assets/dd2/dll/image.bin
rm -rf inputs/assets/dd2/assets
cp -r "$dd2_game/assets" inputs/assets/dd2/assets

# --- Authentic per-game launcher icons (built into ignored inputs/res) ---
python3 tools/build_game_icons.py "$dd1_game" "$dd2_game/assets" inputs/res
