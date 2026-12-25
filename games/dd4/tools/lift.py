#!/usr/bin/env python3
"""Diner Dash 4: Hometown Hero (Gourmet Edition, PE32) to C11 lifter.

Uses the shared PlayFirst Playground x86/x87/SSE lifter in games/dd2/tools/
while pinning DD4's edition SHA-256 and single-EXE memory layout.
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

DD4_EXE_NAME = "dinerdash4.exe"
DD4_EXE_SHA256 = "f342e3d7913b43d8f042f8b7f2fbccf06f929b7b0cdafbf0df0ef4f2865592b8"
DD4_NUM_TUS = 40


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path, help="Directory containing DD4 EXE and assets/")
    parser.add_argument("-o", "--out", type=Path, required=True, help="Output directory for generated C")
    args = parser.parse_args()

    exe_path = args.gamefiles / DD4_EXE_NAME
    if not exe_path.is_file():
        raise FileNotFoundError(f"Expected DD4 executable at {exe_path}")
    digest = hashlib.sha256(exe_path.read_bytes()).hexdigest()
    if digest != DD4_EXE_SHA256:
        raise ValueError(f"Unexpected DD4 EXE SHA-256: {digest} (expected {DD4_EXE_SHA256})")

    exe = pefile.PE(str(exe_path))
    args.out.mkdir(parents=True, exist_ok=True)
    # 0x005a8400 is LuaJIT 1.1's x86 JIT backend check; returning 1 (JIT_S_CPU_UNSUPPORTED)
    # disables runtime x86 code generation so Lua scripts run in LuaJIT's portable C interpreter.
    dd4_exe_hooks = {
        0x006B7EF0,  # TParty::LoseHeart (Freeze Patience)
        0x006B4AC0,  # TPath::Advance (Turbo Flo)
        0x00718370,  # TOven::Update (Instant Cook)
        0x00736410,  # TDrinkStation::Update (Instant Refills)
        0x006B1350,  # TPodium::Update (Instant Refills)
        0x0069B850,  # TScoreManager::AddTipScore (2x Score & Tips)
        0x0069BD00,  # TScoreManager::AddActionScore (2x Score & Tips)
        0x0068D680,  # IsCheatModeEnabled (Built-in PlayFirst Cheats)
    }
    result = lift_module(
        exe,
        "exe",
        args.out / "exe",
        set(),
        {},
        DD4_NUM_TUS,
        prefix="dd4",
        static_setjmp_va=0x0065434C,
        static_longjmp_va=0x00654472,
        return_const_vas={0x005A8400: 1},
        hook_vas=dd4_exe_hooks,
    )

    header = [
        "#pragma once",
        f"#define DD4_EXE_IMAGE_BASE 0x{result['image_base']:08x}u",
        f"#define DD4_EXE_IMAGE_SIZE 0x{result['image_size']:08x}u",
        f"#define DD4_EXE_ENTRY {result['oep']}u",
    ]
    (args.out / "dd4_images.h").write_text("\n".join(header) + "\n", encoding="utf-8")
    print(
        f"dd4 exe: {result['functions']} functions, {result['emitted_instructions']} instructions, "
        f"{sum(result['simd_emitted'].values())} vector operations",
        flush=True,
    )


if __name__ == "__main__":
    main()
