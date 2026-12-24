#!/usr/bin/env python3
"""M0 census inspector for Diner Dash (2004) Director MX 2004 assets and Lingo scripts."""

from __future__ import annotations

import argparse
import json
import os
import struct
from collections import Counter
from typing import Dict, List

from afterburner import load_game_containers


def disassemble_opcodes(code: bytes) -> List[tuple]:
    insns = []
    i = 0
    n = len(code)
    while i < n:
        pc = i
        op = code[i]
        i += 1
        arg = None
        if op >= 0x40:
            if op < 0x80:
                arg = code[i]
                i += 1
            elif op < 0xC0:
                arg = struct.unpack_from(">H", code, i)[0]
                i += 2
            else:
                arg = struct.unpack_from(">I", code, i)[0]
                i += 4
        insns.append((pc, op, arg))
    return insns


def run_census(game_dir: str) -> Dict:
    containers = load_game_containers(game_dir)
    opcode_hist: Counter = Counter()
    get_ops: Counter = Counter()
    set_ops: Counter = Counter()
    movie_props_get: Counter = Counter()
    movie_props_set: Counter = Counter()
    top_props: Counter = Counter()
    the_builtins: Counter = Counter()
    ext_calls: Counter = Counter()

    files_summary = []
    total_scripts = 0
    total_handlers = 0
    total_insns = 0
    total_bytecode = 0

    for cast_name, rel_path, af in containers:
        scripts = af.parse_all_scripts()
        tag_counts = Counter(e.tag for e in af.abmp.values())
        f_handlers = 0
        f_bytes = 0
        script_list = []
        for sc in scripts:
            total_scripts += 1
            f_handlers += len(sc.handlers)
            total_handlers += len(sc.handlers)
            h_names = []
            for h in sc.handlers:
                f_bytes += len(h.bytecode)
                total_bytecode += len(h.bytecode)
                insns = disassemble_opcodes(h.bytecode)
                total_insns += len(insns)
                h_names.append(h.name)
                for idx, (pc, op, arg) in enumerate(insns):
                    opcode_hist[f"0x{op:02x}"] += 1
                    if op == 0x5C:
                        prev_arg = insns[idx - 1][2] if idx > 0 else None
                        get_ops[f"type={arg},prev={prev_arg}"] += 1
                    elif op == 0x5D:
                        prev_arg = insns[idx - 1][2] if idx > 0 else None
                        set_ops[f"type={arg},prev={prev_arg}"] += 1
                    elif op in (0x5F, 0x9F) and arg is not None and arg < len(sc.names):
                        movie_props_get[sc.names[arg]] += 1
                    elif op in (0x60, 0xA0) and arg is not None and arg < len(sc.names):
                        movie_props_set[sc.names[arg]] += 1
                    elif op == 0x72 and arg is not None and arg < len(sc.names):
                        top_props[sc.names[arg]] += 1
                    elif op in (0x66, 0xA6) and arg is not None and arg < len(sc.names):
                        the_builtins[sc.names[arg]] += 1
                    elif op in (0x57, 0x97) and arg is not None and arg < len(sc.names):
                        ext_calls[sc.names[arg]] += 1
            script_list.append(
                {
                    "res_id": sc.res_id,
                    "script_num": sc.script_num,
                    "cast_name": sc.cast_name,
                    "cast_member_num": sc.cast_member_num,
                    "flags": sc.script_flags,
                    "props": sc.property_names,
                    "handlers": h_names,
                }
            )
        files_summary.append(
            {
                "cast_name": cast_name,
                "rel_path": rel_path,
                "codec": af.codec,
                "chunks": len(af.abmp),
                "tags": dict(tag_counts),
                "script_count": len(scripts),
                "handler_count": f_handlers,
                "bytecode_bytes": f_bytes,
                "scripts": script_list,
            }
        )

    return {
        "total_containers": len(containers),
        "total_scripts": total_scripts,
        "total_handlers": total_handlers,
        "total_bytecode_bytes": total_bytecode,
        "total_instructions": total_insns,
        "unique_opcodes": len(opcode_hist),
        "opcode_histogram": dict(sorted(opcode_hist.items())),
        "kOpGet_uses": dict(get_ops.most_common()),
        "kOpSet_uses": dict(set_ops.most_common()),
        "movie_props_get": dict(movie_props_get.most_common()),
        "movie_props_set": dict(movie_props_set.most_common()),
        "top_level_props": dict(top_props.most_common()),
        "the_builtins": dict(the_builtins.most_common()),
        "top_ext_calls": dict(ext_calls.most_common(80)),
        "files": files_summary,
    }


def main() -> None:
    ap = argparse.ArgumentParser(description="Diner Dash M0 Director/Lingo census")
    ap.add_argument("game_dir", help="Path to Diner Dash game directory")
    ap.add_argument("-o", "--output", required=True, help="Output JSON path")
    args = ap.parse_args()

    census = run_census(args.game_dir)
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as f:
        json.dump(census, f, indent=2)

    print(
        f"M0 Census complete: {census['total_containers']} containers, "
        f"{census['total_scripts']} scripts, {census['total_handlers']} handlers, "
        f"{census['total_instructions']} insns ({census['unique_opcodes']} opcodes)"
    )
    print("  kOpGet (0x5c):", census["kOpGet_uses"])
    print("  kOpSet (0x5d):", census["kOpSet_uses"])
    print("  movie_props_get:", census["movie_props_get"])
    print("  movie_props_set:", census["movie_props_set"])
    print("  top_level_props:", census["top_level_props"])
    print("  the_builtins:", census["the_builtins"])


if __name__ == "__main__":
    main()
