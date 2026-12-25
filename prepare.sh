#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
dd1_game=${1:-../dinerdash-recomp/game}
dd2_game=${2:-games/dd2/build/gamefiles}
dd3_game=${3:-games/dd3/build/gamefiles}
dd4_game=${4:-games/dd4/build/gamefiles}
dd5_game=${5:-games/dd5/build/gamefiles}
dd6_game=${6:-games/dd6/build/gamefiles}

mkdir -p inputs/assets/game inputs/assets/dd2/exe inputs/assets/dd2/dll inputs/assets/dd3/exe inputs/assets/dd4/exe inputs/assets/dd5/exe inputs/assets/dd6/exe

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

# --- Diner Dash 3: Flo on the Go ---
python3 games/dd3/tools/lift.py "$dd3_game" -o games/dd3/generated
cp games/dd3/generated/exe/image.bin inputs/assets/dd3/exe/image.bin
rm -rf inputs/assets/dd3/assets
cp -r "$dd3_game/assets" inputs/assets/dd3/assets

# --- Diner Dash 4: Hometown Hero (Gourmet Edition) ---
python3 games/dd4/tools/lift.py "$dd4_game" -o games/dd4/generated
cp games/dd4/generated/exe/image.bin inputs/assets/dd4/exe/image.bin
rm -rf inputs/assets/dd4/assets
cp -r "$dd4_game/assets" inputs/assets/dd4/assets

# --- Diner Dash 5: BOOM! (Collector's Edition) ---
python3 games/dd5/tools/lift.py "$dd5_game" -o games/dd5/generated
cp games/dd5/generated/exe/image.bin inputs/assets/dd5/exe/image.bin
rm -rf inputs/assets/dd5/assets
cp -r "$dd5_game/assets" inputs/assets/dd5/assets

# --- Diner Dash: Flo Through Time ---
python3 games/dd6/tools/lift.py "$dd6_game" -o games/dd6/generated
cp games/dd6/generated/exe/image.bin inputs/assets/dd6/exe/image.bin
rm -rf inputs/assets/dd6/assets
cp -r "$dd6_game/assets" inputs/assets/dd6/assets

# --- Asset directory & case-insensitive indexes for Android AAssetManager ---
python3 - <<'PY'
import os
from pathlib import Path
for tag in ("dd2", "dd3", "dd4", "dd5", "dd6"):
    root = Path("inputs/assets") / tag / "assets"
    lines = []
    for cur, dirs, files in os.walk(root):
        dirs.sort()
        files.sort()
        rel = Path(cur).relative_to(root).as_posix()
        if rel == ".":
            rel = ""
        for d in dirs:
            lines.append(f"D\t{rel}\t{d}\n")
        for f in files:
            lines.append(f"F\t{rel}\t{f}\n")
    (Path("inputs/assets") / tag / "dir_index.txt").write_text("".join(lines), encoding="utf-8")
PY

# --- Authentic per-game launcher icons + Flo collection icon (built into ignored inputs/res) ---
python3 tools/build_game_icons.py "$dd1_game" "$dd2_game/assets" "$dd3_game/assets" "$dd4_game/assets" "$dd5_game/assets" "$dd6_game/assets" inputs/res
