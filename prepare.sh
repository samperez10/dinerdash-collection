#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
dd1_game=${1:-../dinerdash-recomp/game}
dd2_game=${2:-games/dd2/build/gamefiles}

mkdir -p inputs/res/drawable-nodpi inputs/assets/dd2/exe inputs/assets/dd2/dll

# --- Diner Dash 1 ---
python3 games/dd1/tools/lingo_lift.py "$dd1_game" -o games/dd1/generated --tus 16
python3 games/dd1/tools/extract_assets.py "$dd1_game" --res-out inputs/res --assets-out inputs/assets/game
PYTHONPATH=games/dd1/tools python3 - "$dd1_game" <<'PY'
import sys
from pathlib import Path
from shutil import copyfile
from extract_assets import extract_flo_win_rgba

res = Path("inputs/res/drawable-nodpi")
extract_flo_win_rgba(sys.argv[1]).save(res / "dd1_portrait.png")
for shot in ("career-map", "gameplay-order", "gameplay-kitchen"):
    copyfile(Path("games/dd1/docs/screenshots") / (shot + ".png"),
             res / (shot.replace("-", "_") + ".png"))
PY

# --- Diner Dash 2: Restaurant Rescue ---
python3 games/dd2/tools/lift.py "$dd2_game" -o games/dd2/generated
cp games/dd2/generated/exe/image.bin inputs/assets/dd2/exe/image.bin
cp games/dd2/generated/dll/image.bin inputs/assets/dd2/dll/image.bin
rm -rf inputs/assets/dd2/assets
cp -r "$dd2_game/assets" inputs/assets/dd2/assets

python3 - "$dd2_game/assets" <<'PY'
import sys
from pathlib import Path
from PIL import Image

assets = Path(sys.argv[1])
res = Path("inputs/res/drawable-nodpi")

# Portrait for launcher banner and library card
Image.open(assets / "backgrounds/flo_win.png").convert("RGBA").save(res / "dd2_portrait.png")

# Launcher gallery screenshots derived directly from DD2's own retail assets
Image.open(assets / "comics/comic1_1.png").convert("RGB").save(res / "dd2_story_intro.png")
Image.open(assets / "map/map.jpg").convert("RGB").save(res / "dd2_dinertown_map.png")
Image.open(assets / "restaurants/cafe/background.jpg").convert("RGB").save(res / "dd2_darlas_cafe.png")
PY
