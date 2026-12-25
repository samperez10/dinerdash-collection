#!/usr/bin/env python3
"""Diner Dash 3: Flo on the Go (PE32) to C11 lifter.

Uses the shared PlayFirst Playground x86/x87/SSE lifter in games/dd2/tools/
while pinning DD3's edition SHA-256 and single-EXE memory layout.
"""
from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "games" / "dd2" / "tools"))

import pefile
from lift import NUM_TUS, lift_module

DD3_EXE_NAME = "Diner Dash - Flo On The Go.exe"
DD3_EXE_SHA256 = "496bfc2218114542f2dd063a0cf652a471ac265acddd53e972595f11b4f04d5f"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path, help="Directory containing DD3 EXE and assets/")
    parser.add_argument("-o", "--out", type=Path, required=True, help="Output directory for generated C")
    args = parser.parse_args()

    exe_path = args.gamefiles / DD3_EXE_NAME
    if not exe_path.is_file():
        raise FileNotFoundError(f"Expected DD3 executable at {exe_path}")
    digest = hashlib.sha256(exe_path.read_bytes()).hexdigest()
    if digest != DD3_EXE_SHA256:
        raise ValueError(f"Unexpected DD3 EXE SHA-256: {digest} (expected {DD3_EXE_SHA256})")

    exe = pefile.PE(str(exe_path))
    args.out.mkdir(parents=True, exist_ok=True)
    dd3_exe_hooks = {
        0x00438C50,  # TParty::LoseHeart (Freeze Patience)
        0x0043B670,  # TPath::Advance (Turbo Flo)
        0x0041CA90,  # TOrder::Update (Instant Cook)
        0x00411400,  # TDrinkStation::Update (Instant Refills)
        0x00443A70,  # TScoreManager::AddScore (2x Score & Tips)
        0x00447070,  # GetNumUnlockedLevels (Unlock All)
        0x004470B0,  # GetBonusLevelsUnlocked (Unlock All)
    }
    result = lift_module(exe, "exe", args.out / "exe", set(), {}, NUM_TUS, prefix="dd3", hook_vas=dd3_exe_hooks)

    header = [
        "#pragma once",
        f"#define DD3_EXE_IMAGE_BASE 0x{result['image_base']:08x}u",
        f"#define DD3_EXE_IMAGE_SIZE 0x{result['image_size']:08x}u",
        f"#define DD3_EXE_ENTRY {result['oep']}u",
    ]
    (args.out / "dd3_images.h").write_text("\n".join(header) + "\n", encoding="utf-8")
    print(
        f"dd3 exe: {result['functions']} functions, {result['emitted_instructions']} instructions, "
        f"{sum(result['simd_emitted'].values())} vector operations",
        flush=True,
    )


if __name__ == "__main__":
    main()
