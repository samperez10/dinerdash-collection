#!/usr/bin/env python3
"""Unit tests for the Diner Dash Afterburner parser and static Lingo-to-C++17 lifter."""

from __future__ import annotations

import os
import struct
import tempfile
import unittest

from afterburner import LingoHandler, LingoScript, load_game_containers, read_varint
from lingo_lift import SUPPORTED_OPCODES, SymbolTable, decode_insns, lift_all, lift_handler


class TestLingoLifter(unittest.TestCase):
    def test_varint(self) -> None:
        v, p = read_varint(bytes([0x05]), 0)
        self.assertEqual((v, p), (5, 1))
        v, p = read_varint(bytes([0x81, 0x00]), 0)
        self.assertEqual((v, p), (128, 2))
        v, p = read_varint(bytes([0x82, 0x80, 0x01]), 0)
        self.assertEqual((v, p), ((2 << 14) | 1, 3))

    def test_synthetic_handler_lift(self) -> None:
        # return (a + 42)
        code = bytes([
            0x4B, 0,        # getparam 0
            0x41, 42,       # pushint8 42
            0x05,           # add
            0x42, 1,        # pusharglistnoret 1
            0x57, 0,        # extcall return
            0x01,           # ret
        ])
        sc = LingoScript(
            res_id=1,
            script_num=1,
            script_flags=0,
            cast_id=1,
            factory_name="",
            cast_name="test_script",
            cast_member_num=1,
            property_names=[],
            global_names=[],
            literals=[],
            handlers=[LingoHandler("add42", 1, 0, ["a"], [], [], code)],
            names=["return", "add42", "a"],
        )
        syms = SymbolTable()
        cpp = lift_handler("lh_test", sc, sc.handlers[0], syms, "kLits_0")
        self.assertIn("LVal::makeInt(42)", cpp)
        self.assertIn("vm.opAdd", cpp)
        self.assertIn("return (al.argCount() > 0) ? al.argAt(0) : LVal::voidVal();", cpp)

    def test_full_game_if_present(self) -> None:
        repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        game_dir = os.path.join(repo_root, "game")
        if not os.path.exists(os.path.join(game_dir, "Diner Dash.exe")) and not os.path.exists(os.path.join(game_dir, "main.dcr")):
            self.skipTest("Retail game/ directory not staged")

        containers = load_game_containers(game_dir)
        self.assertGreaterEqual(len(containers), 30)

        total_scripts = 0
        total_handlers = 0
        for _, _, af in containers:
            for sc in af.parse_all_scripts():
                total_scripts += 1
                for h in sc.handlers:
                    total_handlers += 1
                    for pc, op, arg, _ in decode_insns(h.bytecode):
                        self.assertIn(op, SUPPORTED_OPCODES, f"Unsupported opcode 0x{op:02x} in {sc.cast_name}.{h.name}@{pc}")

        self.assertEqual(total_scripts, 180)
        self.assertEqual(total_handlers, 1611)

        with tempfile.TemporaryDirectory() as tmp:
            m = lift_all(game_dir, tmp, num_tus=4)
            self.assertEqual(m["scripts"], 180)
            self.assertEqual(m["handlers"], 1611)
            self.assertTrue(os.path.exists(os.path.join(tmp, "lingo_symbols.h")))
            self.assertTrue(os.path.exists(os.path.join(tmp, "lingo_dispatch.cpp")))


if __name__ == "__main__":
    unittest.main()
