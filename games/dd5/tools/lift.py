#!/usr/bin/env python3
"""Diner Dash 5: BOOM! (The Collector's Edition, PE32) to C11 lifter.

Uses the shared PlayFirst Playground x86/x87/SSE lifter in games/dd2/tools/
while pinning DD5's edition SHA-256 and single-EXE memory layout.
"""
from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "games" / "dd2" / "tools"))

import pefile
from lift import lift_module

DD5_EXE_NAME = "Diner Dash 5 - BOOM.exe"
DD5_EXE_SHA256 = "1a6ec5842b7abe31895cc5e73f0b2b87763a9420c8855a808b7fc7f8557593e7"
DD5_NUM_TUS = 32


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path, help="Directory containing DD5 EXE and assets/")
    parser.add_argument("-o", "--out", type=Path, required=True, help="Output directory for generated C")
    args = parser.parse_args()

    exe_path = args.gamefiles / DD5_EXE_NAME
    if not exe_path.is_file():
        raise FileNotFoundError(f"Expected DD5 executable at {exe_path}")
    digest = hashlib.sha256(exe_path.read_bytes()).hexdigest()
    if digest != DD5_EXE_SHA256:
        raise ValueError(f"Unexpected DD5 EXE SHA-256: {digest} (expected {DD5_EXE_SHA256})")

    exe = pefile.PE(str(exe_path))
    args.out.mkdir(parents=True, exist_ok=True)
    dd5_exe_hooks = {
        0x0049BE40,  # TParty::LoseHeart (Freeze Patience)
        0x004A8CC0,  # TPath::Advance (Turbo Flo)
        0x0043E750,  # TOven::Update (Instant Cook)
        0x004C1730,  # TScoreManager::AddActionScore (2x Score & Tips)
        0x004C25E0,  # TScoreManager::AddTipScore (2x Score & Tips)
        0x004CABE0,  # GetNumUnlockedLevels (Unlock All)
        0x00484590,  # GetEndlessUnlocked (Unlock All)
        0x004C6890,  # GetIntSetting (Clean dd5_cheats_cash injection without modal hang)
        0x004C7190,  # IsCheatModeEnabled (Caller-scoped Win Level + Lua CheatsEnabled)
    }
    result = lift_module(
        exe,
        "exe",
        args.out / "exe",
        set(),
        {},
        DD5_NUM_TUS,
        prefix="dd5",
        static_setjmp_va=0x0060BEC0,
        static_longjmp_va=0x0060BE0C,
        hook_vas=dd5_exe_hooks,
    )

    header = [
        "#pragma once",
        f"#define DD5_EXE_IMAGE_BASE 0x{result['image_base']:08x}u",
        f"#define DD5_EXE_IMAGE_SIZE 0x{result['image_size']:08x}u",
        f"#define DD5_EXE_ENTRY {result['oep']}u",
    ]
    (args.out / "dd5_images.h").write_text("\n".join(header) + "\n", encoding="utf-8")
    print(
        f"dd5 exe: {result['functions']} functions, {result['emitted_instructions']} instructions, "
        f"{sum(result['simd_emitted'].values())} vector operations",
        flush=True,
    )


if __name__ == "__main__":
    main()
