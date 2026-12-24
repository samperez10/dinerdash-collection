#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
game=${1:-../dinerdash-recomp/game}
mkdir -p inputs/res/drawable-nodpi
python3 games/dd1/tools/lingo_lift.py "$game" -o games/dd1/generated --tus 16
python3 games/dd1/tools/extract_assets.py "$game" --res-out inputs/res --assets-out inputs/assets/game
PYTHONPATH=games/dd1/tools python3 - "$game" <<'PY'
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
