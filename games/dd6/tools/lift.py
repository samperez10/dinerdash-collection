#!/usr/bin/env python3
"""Diner Dash: Flo Through Time (PE32) to C11 lifter.

Uses the shared PlayFirst Playground x86/x87/SSE lifter in games/dd2/tools/
while pinning Flo Through Time's edition SHA-256 and single-EXE memory layout.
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

DD6_EXE_NAME = "Diner Dash-Flo Through Time.exe"
DD6_EXE_SHA256 = "b49c35e2d71f410677985f0a23f7190950850bb368699581d29884b7a0a5fab8"
DD6_NUM_TUS = 24


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path, help="Directory containing Flo Through Time EXE and assets/")
    parser.add_argument("-o", "--out", type=Path, required=True, help="Output directory for generated C")
    args = parser.parse_args()

    exe_path = args.gamefiles / DD6_EXE_NAME
    if not exe_path.is_file():
        raise FileNotFoundError(f"Expected DD6 executable at {exe_path}")
    digest = hashlib.sha256(exe_path.read_bytes()).hexdigest()
    if digest != DD6_EXE_SHA256:
        raise ValueError(f"Unexpected DD6 EXE SHA-256: {digest} (expected {DD6_EXE_SHA256})")

    exe = pefile.PE(str(exe_path))
    args.out.mkdir(parents=True, exist_ok=True)
    dd6_exe_hooks = {
        0x004A4560,  # TParty::LoseHeart (Freeze Patience)
        0x004AA1A0,  # TPath::Advance (Turbo Flo)
        0x00449C00,  # TOven::Update (Instant Cook)
        0x00428860,  # TDrinkStation::Update (Instant Refills)
        0x004C3410,  # TScoreManager::AddActionScore (2x Score & Tips)
        0x004C37B0,  # TScoreManager::AddTipScore (2x Score & Tips)
        0x004C8EC0,  # IsCheatModeEnabled (Built-in PlayFirst Cheats)
    }
    result = lift_module(
        exe,
        "exe",
        args.out / "exe",
        set(),
        {},
        DD6_NUM_TUS,
        prefix="dd6",
        static_setjmp_va=0x005AEEDC,
        static_longjmp_va=0x005AEE28,
        hook_vas=dd6_exe_hooks,
    )

    header = [
        "#pragma once",
        f"#define DD6_EXE_IMAGE_BASE 0x{result['image_base']:08x}u",
        f"#define DD6_EXE_IMAGE_SIZE 0x{result['image_size']:08x}u",
        f"#define DD6_EXE_ENTRY {result['oep']}u",
    ]
    (args.out / "dd6_images.h").write_text("\n".join(header) + "\n", encoding="utf-8")
    print(
        f"dd6 exe: {result['functions']} functions, {result['emitted_instructions']} instructions, "
        f"{sum(result['simd_emitted'].values())} vector operations",
        flush=True,
    )


if __name__ == "__main__":
    main()
