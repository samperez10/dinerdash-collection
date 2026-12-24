#!/usr/bin/env python3
"""
Static Lingo-to-C++17 Recompiler for Diner Dash (Director MX 2004).

Lifts all Lscr bytecode scripts from main.dcr (or Diner Dash.exe), gamelab_splash.dcr,
and external .cct cast libraries into native C++17 translation units.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import struct
from typing import Dict, List, Set, Tuple

from afterburner import LingoHandler, LingoScript, load_game_containers


# Core Director/Lingo runtime symbols always interned with fixed compile-time IDs
CORE_SYMBOLS = [
    "",
    "void",
    "integer",
    "float",
    "string",
    "symbol",
    "list",
    "proplist",
    "point",
    "rect",
    "color",
    "object",
    "instance",
    "script",
    "member",
    "sprite",
    "castlib",
    "image",
    "sound",
    "window",
    "xtra",
    "me",
    "ancestor",
    "new",
    "rawnew",
    "return",
    "char",
    "word",
    "item",
    "line",
    "bitmap",
    "text",
    "field",
    "palette",
    "filmloop",
    "shape",
    "button",
    "empty",
    "rgb",
    "paletteindex",
    "preparemovie",
    "startmovie",
    "stopmovie",
    "prepareframe",
    "enterframe",
    "exitframe",
    "stepframe",
    "beginsprite",
    "endsprite",
    "mousedown",
    "mouseup",
    "mouseupoutside",
    "rightmousedown",
    "rightmouseup",
    "mouseenter",
    "mouseleave",
    "mousewithin",
    "keydown",
    "keyup",
    "idle",
    "timeout",
    "count",
    "getat",
    "setat",
    "add",
    "append",
    "addat",
    "deleteat",
    "deleteone",
    "deleteall",
    "deleteprop",
    "findpos",
    "findposnear",
    "getone",
    "getpos",
    "getprop",
    "getaprop",
    "setprop",
    "setaprop",
    "getpropat",
    "getpropref",
    "setcontents",
    "setcontentsbefore",
    "setcontentsafter",
    "duplicate",
    "sort",
    "ilk",
    "call",
    "callancestor",
    "sendsprite",
    "sendallsprites",
    "name",
    "number",
    "type",
    "castlibnum",
    "membernum",
    "rect",
    "width",
    "height",
    "left",
    "top",
    "right",
    "bottom",
    "loch",
    "locv",
    "loc",
    "locz",
    "regpoint",
    "visible",
    "blend",
    "blendlevel",
    "ink",
    "rotation",
    "skew",
    "fliph",
    "flipv",
    "forecolor",
    "bgcolor",
    "color",
    "puppet",
    "scriptinstancelist",
    "cursor",
    "quad",
    "html",
    "rtf",
    "font",
    "fontsize",
    "fontstyle",
    "alignment",
    "boxtype",
    "fixedlinespace",
    "depth",
    "usealpha",
    "trimwhitespace",
    "copypixels",
    "fill",
    "draw",
    "crop",
    "setpixel",
    "getpixel",
    "extractalpha",
    "setalpha",
    "createalpha",
    "play",
    "queue",
    "stop",
    "pause",
    "volume",
    "fadeout",
    "fadeto",
    "fadein",
    "status",
    "getplaylist",
    "setplaylist",
    "loopcount",
    "starttime",
    "endtime",
    "loopstarttime",
    "loopendtime",
    "isbusy",
    "channelcount",
    "stage",
    "milliseconds",
    "ticks",
    "runmode",
    "lastchannel",
    "mouseloc",
    "moviepath",
    "itemdelimiter",
    "actorlist",
    "frametempo",
    "alerthook",
    "debugplaybackenabled",
    "frame",
    "stilldown",
    "key",
    "keycode",
    "paramcount",
    "_movie",
    "_player",
    "_system",
    "_global",
    "_sound",
    "_mouse",
    "_key",
    "displaytemplate",
    "resizable",
    "titlebaroptions",
    "minimizebox",
    "pfsetfullscreen",
    "pfxtra",
    "getpref",
    "setpref",
    "value",
    "go",
    "halt",
    "quit",
    "alert",
    "put",
    "puppettempo",
    "puppetsprite",
    "puppetsound",
    "updatestage",
    "clearcaches",
    "red",
    "green",
    "blue",
    "hexstring",
    "inside",
    "intersect",
    "union",
    "offset",
    "inflate",
    "map",
]


def cpp_escape(s: str) -> str:
    out = []
    for ch in s:
        o = ord(ch)
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif 32 <= o < 127:
            out.append(ch)
        else:
            out.append(f"\\x{o:02x}")
    return '"' + "".join(out) + '"'


def sanitize_ident(s: str) -> str:
    s2 = re.sub(r"[^A-Za-z0-9_]", "_", s)
    if not s2 or s2[0].isdigit():
        s2 = "s_" + s2
    return s2


class SymbolTable:
    def __init__(self) -> None:
        self.sym_to_id: Dict[str, int] = {}
        self.id_to_canonical: List[str] = []
        for s in CORE_SYMBOLS:
            self.intern(s)

    def intern(self, name: str) -> int:
        key = name.lower()
        if key in self.sym_to_id:
            return self.sym_to_id[key]
        sid = len(self.id_to_canonical)
        self.sym_to_id[key] = sid
        self.id_to_canonical.append(name)
        return sid


def decode_insns(code: bytes) -> List[Tuple[int, int, int | None, int]]:
    """Returns list of (pc, op, arg, next_pc)."""
    out = []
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
        out.append((pc, op, arg, i))
    return out


SUPPORTED_OPCODES: Set[int] = {
    0x01, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
    0x17, 0x1E, 0x1F, 0x21,
    0x41, 0x42, 0x43, 0x44, 0x45, 0x49, 0x4A, 0x4B, 0x4C, 0x4F,
    0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x5C, 0x5D,
    0x5F, 0x60, 0x61, 0x62, 0x64, 0x65, 0x66, 0x67, 0x6D, 0x70, 0x72,
    0x81, 0x84, 0x85, 0x89, 0x8A, 0x8B, 0x8C, 0x8F, 0x90, 0x91, 0x92,
    0x93, 0x94, 0x95, 0x96, 0x97, 0x9F, 0xA0, 0xA1, 0xA2, 0xA4, 0xA5,
    0xA6, 0xA7, 0xAE, 0xB0, 0xB2,
    0xEF, 0xF1,
}


def lift_handler(
    fn_name: str,
    script: LingoScript,
    handler: LingoHandler,
    syms: SymbolTable,
    lits_var: str,
) -> str:
    insns = decode_insns(handler.bytecode)
    pc_set = {pc for pc, _, _, _ in insns}
    branch_targets: Set[int] = set()

    for pc, op, arg, _ in insns:
        if op in (0x53, 0x93, 0x55, 0x95):
            assert arg is not None
            tgt = pc + arg
            if tgt in pc_set or tgt == len(handler.bytecode):
                branch_targets.add(tgt)
        elif op in (0x54, 0x94):
            assert arg is not None
            tgt = pc - arg
            if tgt in pc_set:
                branch_targets.add(tgt)

    n_params = len(handler.arg_names)
    n_locals = len(handler.local_names)

    lines: List[str] = []
    lines.append(
        f"// {script.cast_name}.{handler.name} (args={n_params}, locals={n_locals}, bytes={len(handler.bytecode)})"
    )
    lines.append(
        f"static LVal {fn_name}(DirectorVM& vm, ScriptInstance* self, const LingoScriptDesc* script, LVal* in_args, int in_argc) {{"
    )
    lines.append(f"    (void)vm; (void)self; (void)script; (void)in_args; (void)in_argc;")
    lines.append(f"    LingoStack st;")
    lines.append(f"    LVal params[{max(1, n_params)}];")
    if n_params > 0:
        lines.append(
            f"    for (int i = 0; i < {n_params}; ++i) params[i] = (i < in_argc) ? in_args[i] : LVal::voidVal();"
        )
    lines.append(f"    LVal locals[{max(1, n_locals)}];")

    def name_sym(idx: int) -> Tuple[int, str]:
        nm = script.names[idx] if 0 <= idx < len(script.names) else f"sym_{idx}"
        return syms.intern(nm), nm

    for pc, op, arg, _ in insns:
        if op not in SUPPORTED_OPCODES:
            raise ValueError(f"Unsupported opcode 0x{op:02x} in {script.cast_name}.{handler.name}@{pc}")
        if pc in branch_targets:
            lines.append(f"lbl_{pc}:;")

        if op == 0x01:  # ret
            lines.append("    return LVal::voidVal();")
        elif op == 0x03:  # pushzero
            lines.append("    st.push(LVal::makeInt(0));")
        elif op == 0x04:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opMul(a, b)); }")
        elif op == 0x05:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opAdd(a, b)); }")
        elif op == 0x06:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opSub(a, b)); }")
        elif op == 0x07:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opDiv(a, b)); }")
        elif op == 0x08:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opMod(a, b)); }")
        elif op == 0x09:
            lines.append("    { LVal a = st.pop(); st.push(vm.opNeg(a)); }")
        elif op == 0x0A:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opJoinStr(a, b, false)); }")
        elif op == 0x0B:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(vm.opJoinStr(a, b, true)); }")
        elif op == 0x0C:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opCmp(a, b) < 0 ? 1 : 0)); }")
        elif op == 0x0D:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opCmp(a, b) <= 0 ? 1 : 0)); }")
        elif op == 0x0E:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opEq(a, b) ? 0 : 1)); }")
        elif op == 0x0F:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opEq(a, b) ? 1 : 0)); }")
        elif op == 0x10:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opCmp(a, b) > 0 ? 1 : 0)); }")
        elif op == 0x11:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opCmp(a, b) >= 0 ? 1 : 0)); }")
        elif op == 0x12:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt((a.isTruthy() && b.isTruthy()) ? 1 : 0)); }")
        elif op == 0x13:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt((a.isTruthy() || b.isTruthy()) ? 1 : 0)); }")
        elif op == 0x14:
            lines.append("    { LVal a = st.pop(); st.push(LVal::makeInt(a.isTruthy() ? 0 : 1)); }")
        elif op == 0x15:
            lines.append("    { LVal b = st.pop(); LVal a = st.pop(); st.push(LVal::makeInt(vm.opContains(a, b) ? 1 : 0)); }")
        elif op == 0x17:
            lines.append(
                "    { LVal src = st.pop(); int ll = st.pop().toInt(); int fl = st.pop().toInt(); "
                "int li = st.pop().toInt(); int fi = st.pop().toInt(); int lw = st.pop().toInt(); int fw = st.pop().toInt(); "
                "int lc = st.pop().toInt(); int fc = st.pop().toInt(); "
                "st.push(vm.opGetChunk(src, fc, lc, fw, lw, fi, li, fl, ll)); }"
            )
        elif op == 0x1E:
            lines.append("    { LVal al = st.pop(); st.push(vm.makeListFromArgList(al)); }")
        elif op == 0x1F:
            lines.append("    { LVal al = st.pop(); st.push(vm.makePropListFromArgList(al)); }")
        elif op == 0x21:
            lines.append("    st.swap();")
        elif op == 0x41:  # pushint8 (signed)
            assert arg is not None
            sv = arg - 256 if arg >= 128 else arg
            lines.append(f"    st.push(LVal::makeInt({sv}));")
        elif op == 0x81 or op == 0xAE:  # pushint16 (signed)
            assert arg is not None
            sv = arg - 65536 if arg >= 32768 else arg
            lines.append(f"    st.push(LVal::makeInt({sv}));")
        elif op == 0xEF:  # pushint32 (signed)
            assert arg is not None
            sv = struct.unpack(">i", struct.pack(">I", arg))[0]
            lines.append(f"    st.push(LVal::makeInt({sv}));")
        elif op == 0xF1:  # pushfloat32
            assert arg is not None
            fv = struct.unpack(">f", struct.pack(">I", arg))[0]
            lines.append(f"    st.push(LVal::makeFloat({fv!r}));")
        elif op == 0x42:  # pusharglistnoret
            assert arg is not None
            lines.append(f"    st.pushArgList({arg}, false);")
        elif op == 0x43:  # pusharglist
            assert arg is not None
            lines.append(f"    st.pushArgList({arg}, true);")
        elif op in (0x44, 0x84):  # pushcons
            assert arg is not None
            lines.append(f"    st.push(vm.literalToVal({lits_var}[{arg}]));")
        elif op in (0x45, 0x85):  # pushsymb
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    st.push(LVal::makeSym({sid}u)); // #{nm}")
        elif op in (0x49, 0x89):  # getglobal
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    st.push(vm.getGlobal({sid}u)); // {nm}")
        elif op in (0x4F, 0x8F):  # setglobal
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    vm.setGlobal({sid}u, st.pop()); // {nm}")
        elif op in (0x4A, 0x8A):  # getprop (on self)
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    st.push(vm.getSelfProp(self, {sid}u)); // {nm}")
        elif op in (0x50, 0x90):  # setprop (on self)
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    vm.setSelfProp(self, {sid}u, st.pop()); // {nm}")
        elif op in (0x4B, 0x8B):  # getparam
            assert arg is not None
            if arg < n_params:
                lines.append(f"    st.push(params[{arg}]);")
            else:
                lines.append("    st.push(LVal::voidVal());")
        elif op in (0x51, 0x91):  # setparam
            assert arg is not None
            if arg < n_params:
                lines.append(f"    params[{arg}] = st.pop();")
            else:
                lines.append("    (void)st.pop();")
        elif op in (0x4C, 0x8C):  # getlocal
            assert arg is not None
            if arg < n_locals:
                lines.append(f"    st.push(locals[{arg}]);")
            else:
                lines.append("    st.push(LVal::voidVal());")
        elif op in (0x52, 0x92):  # setlocal
            assert arg is not None
            if arg < n_locals:
                lines.append(f"    locals[{arg}] = st.pop();")
            else:
                lines.append("    (void)st.pop();")
        elif op in (0x53, 0x93):  # jmp
            assert arg is not None
            lines.append(f"    goto lbl_{pc + arg};")
        elif op in (0x54, 0x94):  # endrepeat
            assert arg is not None
            lines.append(f"    goto lbl_{pc - arg};")
        elif op in (0x55, 0x95):  # jmpifz
            assert arg is not None
            lines.append(f"    if (!st.pop().isTruthy()) goto lbl_{pc + arg};")
        elif op in (0x56, 0x96):  # localcall
            assert arg is not None
            lines.append(f"    {{ LVal al = st.pop(); LVal r = vm.callLocal(script, self, {arg}, al); if (al.argListRet()) st.push(r); }}")
        elif op in (0x57, 0x97):  # extcall
            assert arg is not None
            sid, nm = name_sym(arg)
            if nm.lower() == "return":
                lines.append(
                    "    { LVal al = st.pop(); return (al.argCount() > 0) ? al.argAt(0) : LVal::voidVal(); }"
                )
            else:
                lines.append(
                    f"    {{ LVal al = st.pop(); LVal r = vm.callExt(script, self, {sid}u, al); if (al.argListRet()) st.push(r); }} // {nm}"
                )
        elif op == 0x5C:  # kOpGet (legacy the-properties)
            assert arg is not None
            lines.append(f"    vm.opGetLegacy(st, {arg});")
        elif op == 0x5D:  # kOpSet (legacy set the-properties)
            assert arg is not None
            lines.append(f"    vm.opSetLegacy(st, {arg});")
        elif op in (0x5F, 0x9F):  # getmovieprop
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    st.push(vm.getMovieProp({sid}u)); // {nm}")
        elif op in (0x60, 0xA0):  # setmovieprop
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    vm.setMovieProp({sid}u, st.pop()); // {nm}")
        elif op in (0x61, 0xA1):  # getobjprop
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    {{ LVal o = st.pop(); st.push(vm.getObjProp(o, {sid}u)); }} // .{nm}")
        elif op in (0x62, 0xA2):  # setobjprop
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    {{ LVal v = st.pop(); LVal o = st.pop(); vm.setObjProp(o, {sid}u, v); }} // .{nm}")
        elif op in (0x64, 0xA4):  # peek
            assert arg is not None
            lines.append(f"    st.peek({arg});")
        elif op in (0x65, 0xA5):  # pop N
            assert arg is not None
            lines.append(f"    st.drop({arg});")
        elif op in (0x66, 0xA6):  # thebuiltin
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(
                f"    {{ LVal al = st.pop(); LVal r = vm.evalTheBuiltin({sid}u, al, in_argc); if (al.argListRet()) st.push(r); }} // the {nm}"
            )
        elif op in (0x67, 0xA7):  # objcall
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(
                f"    {{ LVal al = st.pop(); LVal r = vm.callObj(script, self, {sid}u, al); if (al.argListRet()) st.push(r); }} // .{nm}()"
            )
        elif op == 0x6D:  # pushvarref (for chunk mutation getPropRef/setContents)
            assert arg is not None
            if arg == 4:
                lines.append("    { int idx = st.pop().toInt(); st.push(LVal::makeVarRef((idx >= 0 && idx < " + str(max(1, n_params)) + ") ? &params[idx] : nullptr)); }")
            elif arg == 5:
                lines.append("    { int idx = st.pop().toInt(); st.push(LVal::makeVarRef((idx >= 0 && idx < " + str(max(1, n_locals)) + ") ? &locals[idx] : nullptr)); }")
            elif arg in (1, 2):
                lines.append("    { int idx = st.pop().toInt(); st.push(vm.makeGlobalVarRef(script, idx)); }")
            elif arg == 3:
                lines.append("    { int idx = st.pop().toInt(); st.push(vm.makeSelfPropVarRef(self, script, idx)); }")
            else:
                lines.append("    { (void)st.pop(); st.push(LVal::voidVal()); }")
        elif op in (0x70, 0xB0):  # getchainedprop
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    {{ LVal o = st.pop(); st.push(vm.getObjProp(o, {sid}u)); }} // .{nm}")
        elif op in (0x72, 0xB2):  # gettoplevelprop (_movie, _player, etc.)
            assert arg is not None
            sid, nm = name_sym(arg)
            lines.append(f"    st.push(vm.getTopLevelProp({sid}u)); // {nm}")

    if len(handler.bytecode) in branch_targets:
        lines.append(f"lbl_{len(handler.bytecode)}:")
    lines.append("    return LVal::voidVal();")
    lines.append("}")
    return "\n".join(lines)


def lift_all(game_dir: str, out_dir: str, num_tus: int = 16) -> Dict:
    os.makedirs(out_dir, exist_ok=True)
    containers = load_game_containers(game_dir)
    syms = SymbolTable()

    # Collect all scripts deterministically
    all_scripts: List[Tuple[str, str, LingoScript]] = []
    for cast_name, rel_path, af in containers:
        for sc in af.parse_all_scripts():
            all_scripts.append((cast_name, rel_path, sc))
            syms.intern(cast_name)
            syms.intern(sc.cast_name)
            for p in sc.property_names:
                syms.intern(p)
            for g in sc.global_names:
                syms.intern(g)
            for nm in sc.names:
                syms.intern(nm)
            for h in sc.handlers:
                syms.intern(h.name)

    # Partition scripts into num_tus translation units balanced by bytecode bytes
    tu_buckets: List[List[Tuple[int, str, str, LingoScript]]] = [[] for _ in range(num_tus)]
    tu_weights = [0] * num_tus
    for sidx, (cast_name, rel_path, sc) in enumerate(all_scripts):
        weight = sum(len(h.bytecode) for h in sc.handlers) + 32
        best_tu = min(range(num_tus), key=lambda k: tu_weights[k])
        tu_buckets[best_tu].append((sidx, cast_name, rel_path, sc))
        tu_weights[best_tu] += weight

    # Emit lingo_symbols.h
    sym_lines = [
        "#pragma once",
        "#include <cstdint>",
        "#include <cstddef>",
        "#include <string_view>",
        "",
        "namespace dd {",
        "namespace Sym {",
    ]
    used_enum_names: Set[str] = set()
    for sid, canonical in enumerate(syms.id_to_canonical):
        if sid < len(CORE_SYMBOLS):
            ename = "k_" + (sanitize_ident(canonical.lower()) if canonical else "empty_sym")
            if ename not in used_enum_names:
                used_enum_names.add(ename)
                sym_lines.append(f"    constexpr uint32_t {ename} = {sid}u;")
    sym_lines.append(f"    constexpr uint32_t kStaticCount = {len(syms.id_to_canonical)}u;")
    sym_lines.append("} // namespace Sym")
    sym_lines.append("const char* staticSymbolName(uint32_t id);")
    sym_lines.append("uint32_t findStaticSymbol(std::string_view lowerName);")
    sym_lines.append("} // namespace dd")
    with open(os.path.join(out_dir, "lingo_symbols.h"), "w", encoding="utf-8") as f:
        f.write("\n".join(sym_lines) + "\n")

    # Emit each TU lingo_XX.cpp
    script_decls: List[str] = []
    script_refs: List[str] = []
    total_handlers = 0

    for tu_idx in range(num_tus):
        tu_path = os.path.join(out_dir, f"lingo_{tu_idx:02d}.cpp")
        lines = [
            "// Auto-generated by tools/lingo_lift.py — DO NOT EDIT",
            '#include "lingo_vm.h"',
            '#include "lingo_symbols.h"',
            "",
            "namespace dd {",
            "",
        ]
        for sidx, cast_name, rel_path, sc in tu_buckets[tu_idx]:
            lits_var = f"kLits_{sidx}"
            # Emit literal table
            lines.append(f"static const LingoLiteral {lits_var}[] = {{")
            if not sc.literals:
                lines.append("    { LingoLiteral::Kind::Int, 0, 0.0, nullptr },")
            else:
                for lt, lv in sc.literals:
                    if lt == "str":
                        lines.append(f"    {{ LingoLiteral::Kind::Str, 0, 0.0, {cpp_escape(str(lv))} }},")
                    elif lt == "int":
                        lines.append(f"    {{ LingoLiteral::Kind::Int, {int(lv)}, 0.0, nullptr }},")
                    elif lt == "float":
                        lines.append(f"    {{ LingoLiteral::Kind::Float, 0, {repr(float(lv))}, nullptr }},")
                    else:
                        lines.append(f"    {{ LingoLiteral::Kind::Int, {int(lv)}, 0.0, nullptr }},")
            lines.append("};")

            # Emit handlers
            h_entries = []
            for hidx, h in enumerate(sc.handlers):
                fn = f"lh_{sidx}_{hidx}_{sanitize_ident(h.name)}"
                lines.append(lift_handler(fn, sc, h, syms, lits_var))
                lines.append("")
                h_entries.append((syms.intern(h.name), h.name, fn, len(h.arg_names)))
                total_handlers += 1

            # Emit property symbol IDs
            props_var = f"kProps_{sidx}"
            lines.append(f"static const uint32_t {props_var}[] = {{")
            if not sc.property_names:
                lines.append("    0u")
            else:
                lines.append("    " + ", ".join(f"{syms.intern(p)}u" for p in sc.property_names))
            lines.append("};")

            # Emit Lnam symbol IDs (for PushVarRef global/prop lookups)
            names_var = f"kNames_{sidx}"
            lines.append(f"static const uint32_t {names_var}[] = {{")
            if not sc.names:
                lines.append("    0u")
            else:
                lines.append("    " + ", ".join(f"{syms.intern(nm)}u" for nm in sc.names))
            lines.append("};")

            # Emit handler table
            htab_var = f"kHandlers_{sidx}"
            lines.append(f"static const LingoHandlerDesc {htab_var}[] = {{")
            if not h_entries:
                lines.append("    { 0u, \"\", nullptr, 0 },")
            else:
                for hsid, hnm, fn, argc in h_entries:
                    lines.append(f"    {{ {hsid}u, {cpp_escape(hnm)}, &{fn}, {argc} }},")
            lines.append("};")

            desc_var = f"kScriptDesc_{sidx}"
            lines.append(f"extern const LingoScriptDesc {desc_var} = {{")
            lines.append(f"    {sidx},")
            lines.append(f"    {sc.res_id},")
            lines.append(f"    {sc.script_num},")
            lines.append(f"    {sc.cast_member_num},")
            lines.append(f"    {sc.script_flags}u,")
            lines.append(f"    {syms.intern(cast_name)}u,")
            lines.append(f"    {cpp_escape(cast_name)},")
            lines.append(f"    {syms.intern(sc.cast_name)}u,")
            lines.append(f"    {cpp_escape(sc.cast_name)},")
            lines.append(f"    {props_var}, {len(sc.property_names)},")
            lines.append(f"    {names_var}, {len(sc.names)},")
            lines.append(f"    {htab_var}, {len(h_entries)},")
            lines.append("};")
            lines.append("")

            script_decls.append(f"extern const LingoScriptDesc {desc_var};")
            script_refs.append(f"&{desc_var}")

        lines.append("} // namespace dd")
        with open(tu_path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")

    # Emit lingo_dispatch.cpp (symbol table + script registry)
    disp = [
        "// Auto-generated by tools/lingo_lift.py — DO NOT EDIT",
        '#include "lingo_vm.h"',
        '#include "lingo_symbols.h"',
        "#include <unordered_map>",
        "#include <string>",
        "",
        "namespace dd {",
        "",
        "static const char* const kStaticSymbolNames[] = {",
    ]
    for canonical in syms.id_to_canonical:
        disp.append(f"    {cpp_escape(canonical)},")
    disp.append("};")
    disp.append("")
    disp.append("const char* staticSymbolName(uint32_t id) {")
    disp.append("    if (id < Sym::kStaticCount) return kStaticSymbolNames[id];")
    disp.append('    return "";')
    disp.append("}")
    disp.append("")
    disp.append("uint32_t findStaticSymbol(std::string_view lowerName) {")
    disp.append("    static const std::unordered_map<std::string, uint32_t> kMap = []() {")
    disp.append("        std::unordered_map<std::string, uint32_t> m;")
    disp.append("        m.reserve(Sym::kStaticCount * 2);")
    disp.append("        for (uint32_t i = 0; i < Sym::kStaticCount; ++i) {")
    disp.append("            std::string lo(kStaticSymbolNames[i]);")
    disp.append("            for (char& c : lo) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');")
    disp.append("            m.emplace(std::move(lo), i);")
    disp.append("        }")
    disp.append("        return m;")
    disp.append("    }();")
    disp.append("    auto it = kMap.find(std::string(lowerName));")
    disp.append("    return (it != kMap.end()) ? it->second : UINT32_MAX;")
    disp.append("}")
    disp.append("")
    disp.extend(script_decls)
    disp.append("")
    disp.append("static const LingoScriptDesc* const kAllScripts[] = {")
    for ref in script_refs:
        disp.append(f"    {ref},")
    disp.append("};")
    disp.append("")
    disp.append("const LingoScriptDesc* const* getLiftedScripts(size_t& outCount) {")
    disp.append(f"    outCount = {len(script_refs)}u;")
    disp.append("    return kAllScripts;")
    disp.append("}")
    disp.append("} // namespace dd")
    with open(os.path.join(out_dir, "lingo_dispatch.cpp"), "w", encoding="utf-8") as f:
        f.write("\n".join(disp) + "\n")

    manifest = {
        "scripts": len(all_scripts),
        "handlers": total_handlers,
        "static_symbols": len(syms.id_to_canonical),
        "translation_units": num_tus,
    }
    with open(os.path.join(out_dir, "lingo_manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    return manifest


def main() -> None:
    ap = argparse.ArgumentParser(description="Static Lingo-to-C++17 Recompiler for Diner Dash")
    ap.add_argument("game_dir", help="Path to Diner Dash game directory")
    ap.add_argument("-o", "--output", required=True, help="Output directory for generated C++17 files")
    ap.add_argument("--tus", type=int, default=16, help="Number of C++ translation units")
    args = ap.parse_args()

    manifest = lift_all(args.game_dir, args.output, args.tus)
    print(
        f"Lifted {manifest['scripts']} scripts ({manifest['handlers']} handlers, "
        f"{manifest['static_symbols']} symbols) -> {args.output} ({manifest['translation_units']} TUs)"
    )


if __name__ == "__main__":
    main()
