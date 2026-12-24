"""Audit DD2's PFLib imports before generating either module's C code."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re

import pefile


def bindings(exe, engine):
    exports = {}
    for symbol in engine.DIRECTORY_ENTRY_EXPORT.symbols:
        exports[symbol.ordinal] = symbol
        if symbol.name:
            exports[symbol.name] = symbol

    imports = next(d for d in exe.DIRECTORY_ENTRY_IMPORT if d.dll.lower() == b"pflib.dll")
    for item in imports.imports:
        name = item.name.decode("ascii") if item.name else f"#{item.ordinal}"
        symbol = exports.get(item.name or item.ordinal)
        if not symbol or not symbol.address or symbol.forwarder:
            raise ValueError(f"Unresolved PFLib import: {name}")
        section = engine.get_section_by_rva(symbol.address)
        if not section:
            raise ValueError(f"Unmapped PFLib export: {name}")
        yield {
            "symbol": name,
            "slot": item.address,
            "target": engine.OPTIONAL_HEADER.ImageBase + symbol.address,
            "kind": "code" if section.IMAGE_SCN_MEM_EXECUTE else "data",
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path)
    parser.add_argument("--out", type=Path, help="Write the PFLib binding map as JSON")
    parser.add_argument("--dispatch", type=Path, help="Check a Chromadrome-format PFLib recomp_dispatch.c")
    args = parser.parse_args()
    exe = pefile.PE(str(args.gamefiles / "dinerdash2.exe"))
    engine = pefile.PE(str(args.gamefiles / "pflib.dll"))
    entries = list(bindings(exe, engine))
    targets = {entry["target"] for entry in entries if entry["kind"] == "code"}
    counts = Counter(entry["kind"] for entry in entries)
    print(f"{len(entries)} slots: {counts['code']} functions at {len(targets)} addresses, {counts['data']} data")
    if args.out:
        args.out.write_text(json.dumps(entries, indent=2) + "\n")
    if args.dispatch:
        cases = re.findall(r"case\s+0x([a-fA-F0-9]+)u?:\s*sub_", args.dispatch.read_text())
        missing = targets.difference(int(address, 16) for address in cases)
        if missing:
            names = [e["symbol"] for e in entries if e["target"] in missing]
            raise SystemExit(f"Missing {len(names)} functions at {len(missing)} addresses: {names[:3]}")
        print("Every imported function has a dispatch case.")


if __name__ == "__main__":
    main()
