#!/usr/bin/env python3
"""DD2 PE32 to C11, adapted from chromadrome-android cc756d7."""
from __future__ import annotations

import argparse
from pathlib import Path
from check_bindings import bindings
from evaluate import inspect_edition
import collections
import json
import os
import struct
from typing import Dict, List, Optional, Set, Tuple

import capstone
from capstone import x86 as cx86
import pefile
import simd

NUM_TUS = 20

REG32_MAP = {
    cx86.X86_REG_EAX: "eax",
    cx86.X86_REG_ECX: "ecx",
    cx86.X86_REG_EDX: "edx",
    cx86.X86_REG_EBX: "ebx",
    cx86.X86_REG_ESP: "esp",
    cx86.X86_REG_EBP: "ebp",
    cx86.X86_REG_ESI: "esi",
    cx86.X86_REG_EDI: "edi",
}
REG16_MAP = {
    cx86.X86_REG_AX: "eax",
    cx86.X86_REG_CX: "ecx",
    cx86.X86_REG_DX: "edx",
    cx86.X86_REG_BX: "ebx",
    cx86.X86_REG_SP: "esp",
    cx86.X86_REG_BP: "ebp",
    cx86.X86_REG_SI: "esi",
    cx86.X86_REG_DI: "edi",
}
REG8L_MAP = {
    cx86.X86_REG_AL: "eax",
    cx86.X86_REG_CL: "ecx",
    cx86.X86_REG_DL: "edx",
    cx86.X86_REG_BL: "ebx",
}
REG8H_MAP = {
    cx86.X86_REG_AH: "eax",
    cx86.X86_REG_CH: "ecx",
    cx86.X86_REG_DH: "edx",
    cx86.X86_REG_BH: "ebx",
}
ST_REG_MAP = {
    cx86.X86_REG_ST0: 0,
    cx86.X86_REG_ST1: 1,
    cx86.X86_REG_ST2: 2,
    cx86.X86_REG_ST3: 3,
    cx86.X86_REG_ST4: 4,
    cx86.X86_REG_ST5: 5,
    cx86.X86_REG_ST6: 6,
    cx86.X86_REG_ST7: 7,
}

CC_PRED = {
    "e": "cc_e", "z": "cc_e",
    "ne": "cc_ne", "nz": "cc_ne",
    "b": "cc_b", "c": "cc_b", "nae": "cc_b",
    "ae": "cc_ae", "nb": "cc_ae", "nc": "cc_ae",
    "be": "cc_be", "na": "cc_be",
    "a": "cc_a", "nbe": "cc_a",
    "s": "cc_s", "ns": "cc_ns",
    "p": "cc_p", "pe": "cc_p",
    "np": "cc_np", "po": "cc_np",
    "o": "cc_o", "no": "cc_no",
    "l": "cc_l", "nge": "cc_l",
    "ge": "cc_ge", "nl": "cc_ge",
    "le": "cc_le", "ng": "cc_le",
    "g": "cc_g", "nle": "cc_g",
}

JCC_PRED = {f"j{k}": v for k, v in CC_PRED.items()}
SETCC_PRED = {f"set{k}": v for k, v in CC_PRED.items()}
CMOVCC_PRED = {f"cmov{k}": v for k, v in CC_PRED.items()}

FCMOV_PRED = {
    "fcmovb": "cc_b",
    "fcmove": "cc_e",
    "fcmovbe": "cc_be",
    "fcmovu": "cc_p",
    "fcmovnb": "cc_ae",
    "fcmovne": "cc_ne",
    "fcmovnbe": "cc_a",
    "fcmovnu": "cc_np",
}

# Explicitly trap any vector operation without an implementation.
SIMD_GUARDED_PREFIXES = (
    "pf", "pi2", "pmul", "padd", "psub", "punpck", "pack", "pand", "por", "pxor",
    "psrl", "psll", "psra", "pcmp", "pavg", "pmax", "pmin", "psad", "pshuf",
    "pmadd", "pmov", "pswap", "pinsr", "pextr", "femms", "emms", "prefetch",
    "movq", "movd", "movaps", "movups", "movapd", "movupd", "movss", "movsd",
    "movhps", "movlps", "movhlps", "movlhps", "movmsk", "movnt",
    "addps", "subps", "mulps", "divps", "sqrtps", "rsqrtps", "rcpps", "maxps", "minps",
    "addss", "subss", "mulss", "divss", "sqrtss", "rsqrtss", "rcpss", "maxss", "minss",
    "addpd", "subpd", "mulpd", "divpd", "addsd", "subsd", "mulsd", "divsd",
    "andps", "andnps", "orps", "xorps", "andpd", "andnpd", "orpd", "xorpd",
    "cmpps", "cmpss", "cmppd", "cmpsd", "comiss", "ucomiss", "comisd", "ucomisd",
    "shufps", "shufpd", "unpckhps", "unpcklps", "unpckhpd", "unpcklpd",
    "cvt", "stmxcsr", "ldmxcsr", "sfence", "mfence", "lfence",
)


def is_simd_insn(insn: capstone.CsInsn) -> bool:
    m = insn.mnemonic
    op_str = insn.op_str
    # Keep x86 string `movsd`/`cmpsd` distinct from SSE2 `movsd xmm, ...`
    if m in ("movsd", "cmpsd"):
        return "xmm" in op_str
    if m.startswith(SIMD_GUARDED_PREFIXES):
        return True
    return any(r in op_str for r in ("xmm", "mm0", "mm1", "mm2", "mm3", "mm4", "mm5", "mm6", "mm7"))


def parse_msvc_funcinfo(
    pe: pefile.PE, img: bytes, image_base: int, text_lo: int, text_hi: int
) -> Tuple[Set[int], Set[int], Set[int]]:
    """Scan .rdata/.data for MSVC 6.0 (0x19930520) & 7.1 (0x19930522) FuncInfo tables."""
    unwinds: Set[int] = set()
    catches: Set[int] = set()
    funcinfo_vas: Set[int] = set()

    def va_to_off(va: int) -> Optional[int]:
        off = va - image_base
        if 0 <= off <= len(img) - 4:
            return off
        return None

    for sec in pe.sections:
        sname = sec.Name.rstrip(b"\x00")
        if sname not in (b".rdata", b".data"):
            continue
        sec_va = image_base + sec.VirtualAddress
        sdata = sec.get_data()[: sec.Misc_VirtualSize]
        for off in range(0, len(sdata) - 28, 4):
            magic = struct.unpack_from("<I", sdata, off)[0]
            if (magic & 0x1FFFFFFF) not in (0x19930520, 0x19930522):
                continue
            max_state, p_unwind, n_try, p_try = struct.unpack_from("<IIII", sdata, off + 4)
            if max_state > 512 or n_try > 128:
                continue
            valid = False
            if max_state > 0 and p_unwind != 0:
                uoff = va_to_off(p_unwind)
                if uoff is not None and uoff + max_state * 8 <= len(img):
                    ok = True
                    cand_u = []
                    for k in range(max_state):
                        to_st, action = struct.unpack_from("<iI", img, uoff + k * 8)
                        if to_st < -1 or to_st >= max_state:
                            ok = False
                            break
                        if action != 0:
                            if not (text_lo <= action < text_hi):
                                ok = False
                                break
                            cand_u.append(action)
                    if ok:
                        valid = True
                        unwinds.update(cand_u)
            if n_try > 0 and p_try != 0:
                toff = va_to_off(p_try)
                if toff is not None and toff + n_try * 20 <= len(img):
                    for k in range(n_try):
                        try_lo, try_hi, catch_hi, n_catches, p_handlers = struct.unpack_from(
                            "<iiiiI", img, toff + k * 20
                        )
                        if 0 <= n_catches <= 32 and p_handlers != 0:
                            hoff = va_to_off(p_handlers)
                            if hoff is not None and hoff + n_catches * 16 <= len(img):
                                for c in range(n_catches):
                                    _, _, _, addr_of_handler = struct.unpack_from(
                                        "<IIiI", img, hoff + c * 16
                                    )
                                    if text_lo <= addr_of_handler < text_hi:
                                        catches.add(addr_of_handler)
                                        valid = True
            if valid:
                funcinfo_vas.add(sec_va + off)
    return unwinds, catches, funcinfo_vas


def discover_image(pe: pefile.PE, seeds: Set[int]) -> dict:
    """Discover reachable code, jump tables, imports, and function entries in a PE."""
    image_base = pe.OPTIONAL_HEADER.ImageBase
    oep_va = image_base + pe.OPTIONAL_HEADER.AddressOfEntryPoint
    img = pe.get_memory_mapped_image()
    text_sec = next(s for s in pe.sections if s.Name.rstrip(b"\x00") == b".text")
    text_lo = image_base + text_sec.VirtualAddress
    text_size = text_sec.Misc_VirtualSize
    text_hi = text_lo + text_size
    tdata = text_sec.get_data()[:text_size]

    rdata_secs = [s for s in pe.sections if s.Name.rstrip(b"\x00") == b".rdata"]
    if rdata_secs:
        rdata_sec = rdata_secs[0]
        rdata_lo = image_base + rdata_sec.VirtualAddress
        rdata_hi = rdata_lo + rdata_sec.Misc_VirtualSize
    else:
        rdata_lo, rdata_hi = 0, 0

    iat_map: Dict[int, Tuple[str, str, str]] = {}
    if hasattr(pe, "DIRECTORY_ENTRY_IMPORT"):
        for imp in pe.DIRECTORY_ENTRY_IMPORT:
            dll = imp.dll.decode("latin1")
            for s in imp.imports:
                sym = s.name.decode("latin1") if s.name else f"ord_{s.ordinal}"
                cname = f"imp_{s.address:08x}"
                iat_map[s.address] = (dll, sym, cname)

    eh_unwinds, eh_catches, funcinfo_vas = parse_msvc_funcinfo(
        pe, img, image_base, text_lo, text_hi
    )

    func_entries: Set[int] = {oep_va, *seeds}
    func_entries.update(eh_unwinds)
    func_entries.update(eh_catches)

    # Collect speculative .rdata / .data / .data1 pointers into .text (vtables, callbacks),
    # split into Phase 2a (aligned/padded entries like vtable methods) and Phase 2b (unaligned
    # CRT callbacks), both run AFTER Phase 1 so accidental constants (e.g. "RES\0" = 0x00534552)
    # can never corrupt real instructions mid-opcode.
    data_ptr_hi: Set[int] = set()
    data_ptr_lo: Set[int] = set()
    for sec in pe.sections:
        sname = sec.Name.rstrip(b"\x00")
        if sname in (b".rdata", b".data", b".data1"):
            sdata = sec.get_data()[: sec.Misc_VirtualSize]
            for off in range(0, len(sdata) - 3, 4):
                val = struct.unpack_from("<I", sdata, off)[0]
                if text_lo <= val < text_hi:
                    toff = val - text_lo
                    prev = tdata[toff - 1] if toff > 0 else 0xCC
                    prev_is_ret_n = toff >= 3 and tdata[toff - 3] == 0xC2 and tdata[toff - 1] == 0x00
                    b0 = tdata[toff]
                    if (
                        prev in (0xCC, 0x90, 0xC3)
                        or prev_is_ret_n
                        or tdata[toff : toff + 3] == b"\x55\x8b\xec"
                        or tdata[toff : toff + 2] == b"\xff\x25"
                    ):
                        data_ptr_hi.add(val)
                    elif b0 in (
                        0x55, 0x56, 0x57, 0x53, 0x51, 0x68, 0x6A, 0x83, 0x81, 0x8B,
                        0xA1, 0xB0, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC6, 0xC7,
                        0x32, 0x33, 0x31, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF,
                        0xE8, 0xE9,
                    ):
                        data_ptr_lo.add(val)

    # EH stubs: mov eax, FuncInfo; jmp __CxxFrameHandler (either rel32 or FF 25 [iat])
    eh_stubs: Set[int] = set()
    for i in range(len(tdata) - 10):
        if tdata[i] == 0xB8:
            fi_va = struct.unpack_from("<I", tdata, i + 1)[0]
            if fi_va in funcinfo_vas and tdata[i + 5] in (0xE9, 0xFF):
                eh_stubs.add(text_lo + i)
    func_entries.update(eh_stubs)

    # IAT jump thunks (`FF 25 [iat]`): common in MSVC 6.0 for MFC42/MSVCRT calls
    for i in range(len(tdata) - 6):
        if tdata[i] == 0xFF and tdata[i + 1] == 0x25:
            tgt = struct.unpack_from("<I", tdata, i + 2)[0]
            if tgt in iat_map:
                func_entries.add(text_lo + i)

    # MSVC static-destructor thunks registered via `push <thunk_va>; call _atexit`:
    # `mov ecx, <global>; jmp <dtor>` (`B9 imm32 E9 rel32`)
    for i in range(len(tdata) - 5):
        if tdata[i] == 0x68:
            tgt = struct.unpack_from("<I", tdata, i + 1)[0]
            if text_lo <= tgt < text_hi - 10:
                toff = tgt - text_lo
                if tdata[toff] == 0xB9 and tdata[toff + 5] == 0xE9:
                    func_entries.add(tgt)

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True

    code_mask = bytearray(text_size)
    data_mask = bytearray(text_size)
    visited_starts: Set[int] = set()
    work: List[int] = sorted(func_entries)

    insn_size = bytearray(text_size)
    # Compact branch metadata for collect_function_blocks:
    # kind: 1=jmp (target>=0 if direct imm else -1), 2=jcc/loop (target), 3=terminator
    branch_info: Dict[int, Tuple[int, int]] = {}
    jump_tables_by_jmp_va: Dict[int, Tuple[int, List[int], int]] = {}
    jump_tables: Dict[int, List[int]] = {}

    def add_seed(va: int, is_func: bool = False) -> None:
        if text_lo <= va < text_hi:
            if is_func:
                func_entries.add(va)
            if va not in visited_starts:
                work.append(va)

    def read_jump_table(tbl_va: int, max_entries: int = 256) -> List[int]:
        if tbl_va in jump_tables:
            return jump_tables[tbl_va]
        targets: List[int] = []
        off = tbl_va - text_lo
        for k in range(max_entries):
            if off + (k + 1) * 4 > text_size:
                break
            if any(code_mask[off + k * 4 : off + (k + 1) * 4]):
                break
            tgt = struct.unpack_from("<I", tdata, off + k * 4)[0]
            if text_lo <= tgt < text_hi:
                targets.append(tgt)
                for b in range(4):
                    data_mask[off + k * 4 + b] = 1
            else:
                break
        if targets:
            jump_tables[tbl_va] = targets
            for t in targets:
                add_seed(t, is_func=False)
        return targets

    def run_worklist() -> None:
        while work:
            pc = work.pop()
            if not (text_lo <= pc < text_hi) or pc in visited_starts:
                continue
            rel = pc - text_lo
            if code_mask[rel] or data_mask[rel]:
                continue
            visited_starts.add(pc)

            recent: List[capstone.CsInsn] = []
            cur = pc
            while text_lo <= cur < text_hi:
                roff = cur - text_lo
                if code_mask[roff] or data_mask[roff]:
                    break
                dec = list(md.disasm(tdata[roff : min(roff + 64, text_size)], cur, count=1))
                if not dec:
                    break
                insn = dec[0]
                if roff + insn.size > text_size:
                    break
                for k in range(insn.size):
                    code_mask[roff + k] = 1
                insn_size[roff] = insn.size
                recent.append(insn)
                if len(recent) > 8:
                    recent.pop(0)

                m = insn.mnemonic
                if m == "jmp":
                    tgt = (
                        insn.operands[0].imm & 0xFFFFFFFF
                        if insn.operands and insn.operands[0].type == cx86.X86_OP_IMM
                        else -1
                    )
                    branch_info[insn.address] = (1, tgt)
                elif m in JCC_PRED or m in ("jecxz", "loop", "loope", "loopne"):
                    branch_info[insn.address] = (2, insn.operands[0].imm & 0xFFFFFFFF)
                elif m in ("ret", "retn", "retf", "repz ret", "int3", "ud2", "iretd", "hlt"):
                    branch_info[insn.address] = (3, -1)
                for op in insn.operands:
                    if op.type == cx86.X86_OP_IMM:
                        imm = op.imm & 0xFFFFFFFF
                        if text_lo <= imm < text_hi:
                            if m == "call":
                                add_seed(imm, is_func=True)
                            elif m.startswith("j") or m in ("loop", "loope", "loopne"):
                                add_seed(imm, is_func=False)
                            else:
                                off_imm = imm - text_lo
                                prev = tdata[off_imm - 1] if imm > text_lo else 0xCC
                                b0 = tdata[off_imm]
                                is_prologue = (
                                    tdata[off_imm : off_imm + 3] == b"\x55\x8b\xec"
                                    or b0 in (0x55, 0x6A, 0x83, 0x81, 0xA1, 0x56, 0x53, 0x57, 0x8B, 0xC3, 0xC2, 0xD9, 0xDD, 0x33, 0x31, 0xB8, 0xE9)
                                )
                                prev_is_ret_n = (off_imm >= 3 and tdata[off_imm - 3] == 0xC2 and tdata[off_imm - 1] == 0x00)
                                if (
                                    prev in (0xCC, 0x90, 0xC3)
                                    or prev_is_ret_n
                                    or imm in eh_stubs
                                    or (m in ("push", "mov") and is_prologue)
                                ):
                                    add_seed(imm, is_func=True)

                if m == "jmp" and insn.operands:
                    op0 = insn.operands[0]
                    if op0.type == cx86.X86_OP_MEM:
                        disp = op0.mem.disp & 0xFFFFFFFF
                        if op0.mem.base == 0 and op0.mem.index == 0 and disp in iat_map:
                            pass
                        elif op0.mem.scale == 4 and text_lo <= disp < text_hi:
                            # MSVC memmove indexes the last entry of an eight-way
                            # backward copy table with the negated dword count.
                            offset = insn.address - text_lo
                            if (op0.mem.index == cx86.X86_REG_ECX
                                    and tdata[offset - 2:offset] == b"\xf7\xd9"
                                    and disp >= text_lo + 28):
                                tgts = read_jump_table(disp - 28, max_entries=8)
                                bias = -7
                            else:
                                tgts = read_jump_table(disp)
                                bias = 0
                            if not tgts and text_lo <= disp + 4 < text_hi:
                                tgts = read_jump_table(disp + 4)
                                bias = 1
                            if not tgts and text_lo <= disp - 16 < text_hi:
                                cand = read_jump_table(disp - 16, max_entries=4)
                                if len(cand) == 4:
                                    tgts = cand
                                    bias = -4
                            if tgts:
                                jump_tables_by_jmp_va[insn.address] = (disp, tgts, bias)
                        elif op0.mem.scale == 4 and rdata_lo <= disp < rdata_hi:
                            roff_t = disp - image_base
                            tgts = []
                            for k in range(256):
                                if roff_t + (k + 1) * 4 > len(img):
                                    break
                                tgt = struct.unpack_from("<I", img, roff_t + k * 4)[0]
                                if text_lo <= tgt < text_hi:
                                    tgts.append(tgt)
                                    add_seed(tgt, is_func=False)
                                else:
                                    break
                            if tgts:
                                jump_tables_by_jmp_va[insn.address] = (disp, tgts, 0)
                    elif op0.type == cx86.X86_OP_REG:
                        for prev_i in reversed(recent[:-1]):
                            if prev_i.mnemonic == "mov" and len(prev_i.operands) == 2:
                                pop1 = prev_i.operands[1]
                                if pop1.type == cx86.X86_OP_MEM and pop1.mem.scale == 4:
                                    disp = pop1.mem.disp & 0xFFFFFFFF
                                    if text_lo <= disp < text_hi:
                                        tgts = read_jump_table(disp)
                                        if tgts:
                                            for t in tgts:
                                                func_entries.add(t)
                                        break

                if m in ("ret", "retn", "retf", "repz ret", "jmp", "int3", "ud2", "iretd", "hlt"):
                    break
                cur = insn.address + insn.size

    # Phase 1: high-confidence code reachable from OEP, seeds, EH tables, and thunks.
    run_worklist()

    BAD_SPEC_MNEMS = {
        "les", "lds", "into", "aam", "aad", "daa", "das", "aaa", "aas",
        "in", "out", "insb", "insw", "insd", "outsb", "outsw", "outsd",
        "cli", "sti", "hlt", "iretd", "retf", "lcall", "ljmp", "ud2", "enter",
        "bound", "arpl", "salc",
    }
    SEG_REGS = {
        cx86.X86_REG_CS, cx86.X86_REG_DS, cx86.X86_REG_ES,
        cx86.X86_REG_SS, cx86.X86_REG_FS, cx86.X86_REG_GS,
    }

    def is_clean_speculative(start_va: int) -> bool:
        cur = start_va
        for _ in range(24):
            if not (text_lo <= cur < text_hi):
                return False
            r = cur - text_lo
            if data_mask[r]:
                return False
            if code_mask[r]:
                return insn_size[r] > 0  # Clean merge onto instruction boundary
            dec = list(md.disasm(tdata[r : min(r + 16, text_size)], cur, count=1))
            if not dec:
                return False
            ins = dec[0]
            if r + ins.size > text_size:
                return False
            for k in range(1, ins.size):
                if code_mask[r + k] or data_mask[r + k]:
                    return False
            m = ins.mnemonic
            if m in BAD_SPEC_MNEMS:
                return False
            if m in ("pop", "push") and ins.operands and ins.operands[0].type == cx86.X86_OP_REG and ins.operands[0].reg in SEG_REGS:
                return False
            if m in ("call", "jmp") and ins.operands and ins.operands[0].type == cx86.X86_OP_IMM:
                tgt = ins.operands[0].imm & 0xFFFFFFFF
                if not (text_lo <= tgt < text_hi):
                    return False
            if m in ("ret", "retn", "repz ret", "jmp", "int3"):
                return True
            cur = ins.address + ins.size
        return True

    # Phase 2a (padded vtables/prologues) then Phase 2b (unaligned CRT callbacks),
    # processed in ascending address order one candidate at a time so each real function
    # claims its entire CFG in code_mask before any higher-address constant is tested.
    for is_lo, candidates in ((False, data_ptr_hi), (True, data_ptr_lo)):
        for val in sorted(candidates):
            rel = val - text_lo
            if data_mask[rel]:
                continue
            if code_mask[rel]:
                if insn_size[rel] > 0:
                    func_entries.add(val)
                continue
            if not is_clean_speculative(val):
                continue
            func_entries.add(val)
            if val not in visited_starts:
                work.append(val)
                run_worklist()

    func_entries = {va for va in func_entries if text_lo <= va < text_hi and insn_size[va - text_lo] > 0}

    return {
        "oep": oep_va,
        "text_lo": text_lo,
        "text_hi": text_hi,
        "tdata": tdata,
        "iat_map": iat_map,
        "insn_size": insn_size,
        "branch_info": branch_info,
        "func_entries": func_entries,
        "jump_tables_by_jmp_va": jump_tables_by_jmp_va,
    }


def collect_function_blocks(
    entry: int,
    text_lo: int,
    text_hi: int,
    insn_size: bytearray,
    branch_info: Dict[int, Tuple[int, int]],
    func_entries: Set[int],
    jump_tables_by_jmp_va: Dict[int, Tuple[int, List[int], int]],
    iat_map: Dict[int, Tuple[str, str, str]],
) -> Tuple[List[int], Set[int]]:
    owned: Set[int] = set()
    labels: Set[int] = set()
    work: List[int] = [entry]
    visited_heads: Set[int] = set()

    def has_insn(va: int) -> bool:
        return text_lo <= va < text_hi and insn_size[va - text_lo] > 0

    while work:
        pc = work.pop()
        if pc in visited_heads or not has_insn(pc):
            continue
        if pc != entry and pc in func_entries:
            continue
        visited_heads.add(pc)

        cur = pc
        while has_insn(cur):
            if cur != entry and cur in func_entries:
                break
            if cur in owned:
                break
            owned.add(cur)
            nxt = cur + insn_size[cur - text_lo]
            binfo = branch_info.get(cur)

            if binfo is None:
                cur = nxt
            elif binfo[0] == 1:
                if cur in jump_tables_by_jmp_va:
                    _, tgts, _ = jump_tables_by_jmp_va[cur]
                    for t in tgts:
                        if has_insn(t) and (t == entry or t not in func_entries):
                            labels.add(t)
                            work.append(t)
                elif binfo[1] >= 0:
                    tgt = binfo[1]
                    if has_insn(tgt) and (tgt == entry or tgt not in func_entries):
                        labels.add(tgt)
                        work.append(tgt)
                break
            elif binfo[0] == 2:
                tgt = binfo[1]
                if has_insn(tgt) and (tgt == entry or tgt not in func_entries):
                    labels.add(tgt)
                    work.append(tgt)
                cur = nxt
            else:
                break

    return sorted(owned), labels


class Lifter:
    def __init__(
        self,
        disc: dict,
        static_setjmp_va: int = 0x1009C0B4,
        static_longjmp_va: int = 0x1009C0AD,
        return_const_vas: Optional[Dict[int, int]] = None,
        hook_vas: Optional[Set[int]] = None,
    ) -> None:
        self.static_setjmp_va = static_setjmp_va
        self.static_longjmp_va = static_longjmp_va
        self.return_const_vas: Dict[int, int] = return_const_vas or {}
        self.hook_vas: Set[int] = set(hook_vas or ())
        self.tdata: bytes = disc["tdata"]
        self.tdata_mv = memoryview(self.tdata)
        self.insn_size: bytearray = disc["insn_size"]
        self.branch_info: Dict[int, Tuple[int, int]] = disc["branch_info"]
        self.func_entries: Set[int] = disc["func_entries"]
        self.iat_map: Dict[int, Tuple[str, str, str]] = disc["iat_map"]
        self.jump_tables: Dict[int, Tuple[int, List[int], int]] = disc["jump_tables_by_jmp_va"]
        self.text_lo: int = disc["text_lo"]
        self.text_hi: int = disc["text_hi"]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.unhandled: collections.Counter = collections.Counter()
        self.simd_emitted: collections.Counter = collections.Counter()
        self._fn_setjmp_count: int = 0
        # Identify _setjmp / _setjmp3 IAT slots and their FF 25 jump thunks so calls
        # can be inlined with real host C11 setjmp() buffers scoped to the caller.
        self.setjmp_iat_vas: Set[int] = {
            va for va, (_, sym, _) in self.iat_map.items() if sym in ("_setjmp3", "_setjmp", "setjmp")
        }
        self.setjmp_thunks: Set[int] = set()
        for fva in self.func_entries:
            off = fva - self.text_lo
            if (
                off + 6 <= len(self.tdata)
                and self.tdata[off] == 0xFF
                and self.tdata[off + 1] == 0x25
                and struct.unpack_from("<I", self.tdata, off + 2)[0] in self.setjmp_iat_vas
            ):
                self.setjmp_thunks.add(fva)

    def mem_ea(self, op) -> str:
        parts: List[str] = []
        if op.mem.base != 0:
            bname = REG32_MAP.get(op.mem.base)
            if not bname:
                raise ValueError(f"unsupported base reg {op.mem.base}")
            parts.append(f"ctx->{bname}")
        if op.mem.index != 0:
            iname = REG32_MAP.get(op.mem.index)
            if not iname:
                raise ValueError(f"unsupported index reg {op.mem.index}")
            if op.mem.scale == 1:
                parts.append(f"ctx->{iname}")
            else:
                parts.append(f"(ctx->{iname} * {op.mem.scale}u)")
        disp = op.mem.disp & 0xFFFFFFFF
        if disp != 0 or not parts:
            parts.append(f"0x{disp:08x}u")
        return "(" + " + ".join(parts) + ")" if len(parts) > 1 else parts[0]

    def read_op(self, op, size_override: Optional[int] = None) -> str:
        sz = size_override or op.size
        if op.type == cx86.X86_OP_REG:
            r = op.reg
            if r in REG32_MAP:
                return f"ctx->{REG32_MAP[r]}"
            if r in REG16_MAP:
                return f"reg_get16(ctx->{REG16_MAP[r]})"
            if r in REG8L_MAP:
                return f"reg_get8l(ctx->{REG8L_MAP[r]})"
            if r in REG8H_MAP:
                return f"reg_get8h(ctx->{REG8H_MAP[r]})"
            raise ValueError(f"unsupported read reg {r}")
        if op.type == cx86.X86_OP_IMM:
            if sz == 1:
                return f"0x{op.imm & 0xFF:02x}u"
            if sz == 2:
                return f"0x{op.imm & 0xFFFF:04x}u"
            return f"0x{op.imm & 0xFFFFFFFF:08x}u"
        if op.type == cx86.X86_OP_MEM:
            ea = self.mem_ea(op)
            if op.mem.segment == cx86.X86_REG_FS:
                if sz != 4:
                    raise ValueError(f"unsupported fs read size {sz}")
                return f"fs_rd32(ctx, {ea})"
            if sz == 1:
                return f"mem_rd8(ctx->mem, {ea})"
            if sz == 2:
                return f"mem_rd16(ctx->mem, {ea})"
            if sz == 4:
                return f"mem_rd32(ctx->mem, {ea})"
            if sz == 8:
                return f"mem_rd64(ctx->mem, {ea})"
            raise ValueError(f"unsupported mem read size {sz}")
        raise ValueError(f"unsupported op type {op.type}")

    def write_op(self, op, val_expr: str, size_override: Optional[int] = None) -> str:
        sz = size_override or op.size
        if op.type == cx86.X86_OP_REG:
            r = op.reg
            if r in REG32_MAP:
                return f"ctx->{REG32_MAP[r]} = ({val_expr});"
            if r in REG16_MAP:
                return f"reg_set16(&ctx->{REG16_MAP[r]}, (uint16_t)({val_expr}));"
            if r in REG8L_MAP:
                return f"reg_set8l(&ctx->{REG8L_MAP[r]}, (uint8_t)({val_expr}));"
            if r in REG8H_MAP:
                return f"reg_set8h(&ctx->{REG8H_MAP[r]}, (uint8_t)({val_expr}));"
            raise ValueError(f"unsupported write reg {r}")
        if op.type == cx86.X86_OP_MEM:
            ea = self.mem_ea(op)
            if op.mem.segment == cx86.X86_REG_FS:
                return f"fs_wr32(ctx, {ea}, (uint32_t)({val_expr}));"
            if sz == 1:
                return f"mem_wr8(ctx->mem, {ea}, (uint8_t)({val_expr}));"
            if sz == 2:
                return f"mem_wr16(ctx->mem, {ea}, (uint16_t)({val_expr}));"
            if sz == 4:
                return f"mem_wr32(ctx->mem, {ea}, (uint32_t)({val_expr}));"
            if sz == 8:
                return f"mem_wr64(ctx->mem, {ea}, (uint64_t)({val_expr}));"
            raise ValueError(f"unsupported mem write size {sz}")
        raise ValueError(f"unsupported write op type {op.type}")

    def read_fpu_mem(self, op) -> str:
        ea = self.mem_ea(op)
        if op.size == 4:
            return f"(double)mem_rd_f32(ctx->mem, {ea})"
        if op.size == 8:
            return f"mem_rd_f64(ctx->mem, {ea})"
        if op.size == 10:
            return f"mem_rd_f80_to_f64(ctx->mem, {ea})"
        raise ValueError(f"unsupported fpu mem size {op.size}")

    def read_fpu_int(self, op) -> str:
        ea = self.mem_ea(op)
        if op.size == 2:
            return f"(double)(int16_t)mem_rd16(ctx->mem, {ea})"
        if op.size == 4:
            return f"(double)(int32_t)mem_rd32(ctx->mem, {ea})"
        if op.size == 8:
            return f"(double)(int64_t)mem_rd64(ctx->mem, {ea})"
        raise ValueError(f"unsupported fpu int size {op.size}")

    def branch_target(self, target_va: int, entry: int, owned_set: Set[int]) -> str:
        if target_va in owned_set and (target_va == entry or target_va not in self.func_entries):
            return f"goto L_{target_va:06x};"
        if target_va in self.func_entries:
            return f"{{ sub_{target_va:06x}(ctx); return; }}"
        return f"{{ recomp_dispatch(ctx, 0x{target_va:08x}u); return; }}"

    def bits_suffix(self, sz: int) -> str:
        if sz == 1:
            return "8"
        if sz == 2:
            return "16"
        if sz == 4:
            return "32"
        raise ValueError(f"unsupported integer op size {sz}")

    def lift_insn(self, insn: capstone.CsInsn, entry: int, owned_set: Set[int]) -> str:
        m = insn.mnemonic
        ops = insn.operands
        va = insn.address
        nxt = va + insn.size

        if m.startswith("lock "):
            m = m[5:]

        # No-ops, system & guarded traps
        if m in ("nop", "wait", "fwait", "fnop"):
            return "/* nop */"
        if m in ("int3", "int1", "ud2", "hlt", "iretd"):
            return f'recomp_unimplemented(ctx, 0x{va:08x}u, "{m}"); return;'
        if m in ("out", "in", "outsb", "outsw", "outsd", "insb", "insw", "insd", "cli", "sti", "retf", "lcall", "ljmp", "les", "lds", "into"):
            return f'recomp_unimplemented(ctx, 0x{va:08x}u, "privileged/far {m}"); return;'
        if m == "cpuid":
            return "recomp_cpuid(ctx);"
        if m == "rdtsc":
            return "recomp_rdtsc(ctx);"
        if is_simd_insn(insn):
            self.simd_emitted[m] += 1
            return simd.emit(self, insn)

        # Flags & misc scalar
        if m == "sahf":
            return "ctx->eflags = (ctx->eflags & ~0xD5u) | (((ctx->eax >> 8) & 0xD5u));"
        if m == "lahf":
            return "reg_set8h(&ctx->eax, (uint8_t)((ctx->eflags & 0xD5u) | 0x02u));"
        if m == "clc":
            return "ctx->eflags &= ~RECOMP_FLAG_CF;"
        if m == "stc":
            return "ctx->eflags |= RECOMP_FLAG_CF;"
        if m == "cmc":
            return "ctx->eflags ^= RECOMP_FLAG_CF;"
        if m == "salc":
            return "reg_set8l(&ctx->eax, (ctx->eflags & RECOMP_FLAG_CF) ? 0xFFu : 0x00u);"
        if m == "cbw":
            return "reg_set16(&ctx->eax, (uint16_t)(int16_t)(int8_t)reg_get8l(ctx->eax));"
        if m == "cwde":
            return "ctx->eax = (uint32_t)(int32_t)(int16_t)reg_get16(ctx->eax);"
        if m == "cwd":
            return "reg_set16(&ctx->edx, ((int16_t)reg_get16(ctx->eax) < 0) ? 0xFFFFu : 0u);"
        if m == "cdq":
            return "ctx->edx = ((int32_t)ctx->eax < 0) ? 0xFFFFFFFFu : 0u;"
        if m == "aam":
            imm = (ops[0].imm & 0xFF) if ops else 10
            if imm == 0:
                return f'recomp_unimplemented(ctx, 0x{va:08x}u, "aam div0"); return;'
            return (
                f"{{ uint8_t _al = reg_get8l(ctx->eax); "
                f"reg_set8h(&ctx->eax, (uint8_t)(_al / {imm}u)); "
                f"reg_set8l(&ctx->eax, alu_logic8(ctx, (uint8_t)(_al % {imm}u))); }}"
            )
        if m == "bswap":
            return self.write_op(ops[0], f"__builtin_bswap32({self.read_op(ops[0], 4)})", 4)

        # Data movement
        if m == "mov":
            seg_regs = (cx86.X86_REG_ES, cx86.X86_REG_CS, cx86.X86_REG_SS,
                        cx86.X86_REG_DS, cx86.X86_REG_FS, cx86.X86_REG_GS)
            if ops[0].type == cx86.X86_OP_REG and ops[0].reg in seg_regs:
                # Segment-register load: flat 32-bit guest model, no state to update.
                return "(void)ctx;"
            if ops[1].type == cx86.X86_OP_REG and ops[1].reg in seg_regs and ops[0].size == 2:
                # mov r16, sreg (e.g. mov ax, es) - report the selector as 0x3b/0x23-ish; flat model
                return self.write_op(ops[0], "0x2bu", 2)
            return self.write_op(ops[0], self.read_op(ops[1], ops[0].size))
        if m == "movzx":
            return self.write_op(ops[0], f"(uint32_t)({self.read_op(ops[1])})")
        if m == "movsx":
            ssz = ops[1].size
            cast = "(int8_t)" if ssz == 1 else "(int16_t)"
            return self.write_op(ops[0], f"(uint32_t)(int32_t){cast}({self.read_op(ops[1])})")
        if m == "lea":
            return self.write_op(ops[0], self.mem_ea(ops[1]))
        if m in CMOVCC_PRED:
            sz = ops[0].size
            return f"if ({CMOVCC_PRED[m]}(ctx)) {{ {self.write_op(ops[0], self.read_op(ops[1], sz), sz)} }}"
        if m == "xchg":
            sz = ops[0].size
            ctype = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t"}[sz]
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                b = self.bits_suffix(sz)
                return (
                    f"{{ uint32_t _ea = {ea}; {ctype} _t = mem_rd{b}(ctx->mem, _ea); "
                    f"mem_wr{b}(ctx->mem, _ea, {self.read_op(ops[1], sz)}); "
                    f"{self.write_op(ops[1], '_t', sz)} }}"
                )
            if ops[1].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[1])
                b = self.bits_suffix(sz)
                return (
                    f"{{ uint32_t _ea = {ea}; {ctype} _t = mem_rd{b}(ctx->mem, _ea); "
                    f"mem_wr{b}(ctx->mem, _ea, {self.read_op(ops[0], sz)}); "
                    f"{self.write_op(ops[0], '_t', sz)} }}"
                )
            return (
                f"{{ {ctype} _t = {self.read_op(ops[0], sz)}; "
                f"{self.write_op(ops[0], self.read_op(ops[1], sz), sz)} "
                f"{self.write_op(ops[1], '_t', sz)} }}"
            )
        if m == "xadd":
            sz = ops[0].size
            b = self.bits_suffix(sz)
            ctype = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t"}[sz]
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return (
                    f"{{ uint32_t _ea = {ea}; {ctype} _old = mem_rd{b}(ctx->mem, _ea); "
                    f"{ctype} _sum = alu_add{b}(ctx, _old, {self.read_op(ops[1], sz)}); "
                    f"mem_wr{b}(ctx->mem, _ea, _sum); {self.write_op(ops[1], '_old', sz)} }}"
                )
            return (
                f"{{ {ctype} _old = {self.read_op(ops[0], sz)}; "
                f"{ctype} _sum = alu_add{b}(ctx, _old, {self.read_op(ops[1], sz)}); "
                f"{self.write_op(ops[0], '_sum', sz)} {self.write_op(ops[1], '_old', sz)} }}"
            )
        if m == "cmpxchg":
            sz = ops[0].size
            b = self.bits_suffix(sz)
            ctype = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t"}[sz]
            acc_rd = {1: "reg_get8l(ctx->eax)", 2: "reg_get16(ctx->eax)", 4: "ctx->eax"}[sz]
            acc_wr = {
                1: "reg_set8l(&ctx->eax, _dst);",
                2: "reg_set16(&ctx->eax, _dst);",
                4: "ctx->eax = _dst;",
            }[sz]
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return (
                    f"{{ uint32_t _ea = {ea}; {ctype} _dst = mem_rd{b}(ctx->mem, _ea); "
                    f"(void)alu_sub{b}(ctx, {acc_rd}, _dst); "
                    f"if (cc_zf(ctx)) {{ mem_wr{b}(ctx->mem, _ea, {self.read_op(ops[1], sz)}); }} "
                    f"else {{ {acc_wr} }} }}"
                )
            return (
                f"{{ {ctype} _dst = {self.read_op(ops[0], sz)}; "
                f"(void)alu_sub{b}(ctx, {acc_rd}, _dst); "
                f"if (cc_zf(ctx)) {{ {self.write_op(ops[0], self.read_op(ops[1], sz), sz)} }} "
                f"else {{ {acc_wr} }} }}"
            )

        # Stack
        if m == "push":
            if ops[0].type == cx86.X86_OP_IMM:
                return f"push32(ctx, 0x{ops[0].imm & 0xFFFFFFFF:08x}u);"
            if ops[0].type == cx86.X86_OP_REG and ops[0].reg in (
                cx86.X86_REG_CS, cx86.X86_REG_DS, cx86.X86_REG_ES,
                cx86.X86_REG_SS, cx86.X86_REG_FS, cx86.X86_REG_GS,
            ):
                return "push32(ctx, 0u);"
            if ops[0].size == 2:
                return f"push16(ctx, {self.read_op(ops[0], 2)});"
            return f"push32(ctx, {self.read_op(ops[0], 4)});"
        if m == "pop":
            if ops[0].type == cx86.X86_OP_REG and ops[0].reg in (
                cx86.X86_REG_CS, cx86.X86_REG_DS, cx86.X86_REG_ES,
                cx86.X86_REG_SS, cx86.X86_REG_FS, cx86.X86_REG_GS,
            ):
                return "(void)pop32(ctx);"
            if ops[0].size == 2:
                return self.write_op(ops[0], "pop16(ctx)", 2)
            return self.write_op(ops[0], "pop32(ctx)", 4)
        if m in ("pushad", "pushal"):
            return (
                "{ uint32_t _sp = ctx->esp; push32(ctx, ctx->eax); push32(ctx, ctx->ecx); "
                "push32(ctx, ctx->edx); push32(ctx, ctx->ebx); push32(ctx, _sp); "
                "push32(ctx, ctx->ebp); push32(ctx, ctx->esi); push32(ctx, ctx->edi); }"
            )
        if m in ("popad", "popal"):
            return (
                "{ ctx->edi = pop32(ctx); ctx->esi = pop32(ctx); ctx->ebp = pop32(ctx); "
                "(void)pop32(ctx); ctx->ebx = pop32(ctx); ctx->edx = pop32(ctx); "
                "ctx->ecx = pop32(ctx); ctx->eax = pop32(ctx); }"
            )
        if m == "leave":
            return "ctx->esp = ctx->ebp; ctx->ebp = pop32(ctx);"
        if m == "enter":
            frame_sz = ops[0].imm & 0xFFFF
            nest = ops[1].imm & 0x1F
            if nest == 0:
                return f"push32(ctx, ctx->ebp); ctx->ebp = ctx->esp; ctx->esp -= 0x{frame_sz:x}u;"
            return f'recomp_unimplemented(ctx, 0x{va:08x}u, "enter nested"); return;'
        if m == "pushfd":
            return "push32(ctx, ctx->eflags);"
        if m == "popfd":
            return "ctx->eflags = pop32(ctx);"

        # ALU binary ops
        if m in ("add", "adc", "sub", "sbb"):
            sz = ops[0].size
            b = self.bits_suffix(sz)
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                rhs = self.read_op(ops[1], sz)
                return f"{{ uint32_t _ea = {ea}; mem_wr{b}(ctx->mem, _ea, alu_{m}{b}(ctx, mem_rd{b}(ctx->mem, _ea), {rhs})); }}"
            return self.write_op(ops[0], f"alu_{m}{b}(ctx, {self.read_op(ops[0], sz)}, {self.read_op(ops[1], sz)})", sz)

        if m == "cmp":
            sz = ops[0].size
            b = self.bits_suffix(sz)
            return f"(void)alu_sub{b}(ctx, {self.read_op(ops[0], sz)}, {self.read_op(ops[1], sz)});"

        if m == "test":
            sz = ops[0].size
            b = self.bits_suffix(sz)
            return f"(void)alu_logic{b}(ctx, ({self.read_op(ops[0], sz)}) & ({self.read_op(ops[1], sz)}));"

        if m in ("and", "or", "xor"):
            op_c = {"and": "&", "or": "|", "xor": "^"}[m]
            sz = ops[0].size
            b = self.bits_suffix(sz)
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                rhs = self.read_op(ops[1], sz)
                return f"{{ uint32_t _ea = {ea}; mem_wr{b}(ctx->mem, _ea, alu_logic{b}(ctx, mem_rd{b}(ctx->mem, _ea) {op_c} ({rhs}))); }}"
            return self.write_op(ops[0], f"alu_logic{b}(ctx, ({self.read_op(ops[0], sz)}) {op_c} ({self.read_op(ops[1], sz)}))", sz)

        # Unary ALU
        if m in ("inc", "dec", "neg"):
            sz = ops[0].size
            b = self.bits_suffix(sz)
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return f"{{ uint32_t _ea = {ea}; mem_wr{b}(ctx->mem, _ea, alu_{m}{b}(ctx, mem_rd{b}(ctx->mem, _ea))); }}"
            return self.write_op(ops[0], f"alu_{m}{b}(ctx, {self.read_op(ops[0], sz)})", sz)

        if m == "not":
            sz = ops[0].size
            b = self.bits_suffix(sz)
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return f"{{ uint32_t _ea = {ea}; mem_wr{b}(ctx->mem, _ea, ~mem_rd{b}(ctx->mem, _ea)); }}"
            return self.write_op(ops[0], f"~({self.read_op(ops[0], sz)})", sz)

        # Shifts & rotates
        if m in ("shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr"):
            fn = "shl" if m == "sal" else m
            sz = ops[0].size
            b = self.bits_suffix(sz)
            cnt = self.read_op(ops[1], 1) if len(ops) == 2 else "1u"
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return f"{{ uint32_t _ea = {ea}; mem_wr{b}(ctx->mem, _ea, alu_{fn}{b}(ctx, mem_rd{b}(ctx->mem, _ea), (uint8_t)({cnt}))); }}"
            return self.write_op(ops[0], f"alu_{fn}{b}(ctx, {self.read_op(ops[0], sz)}, (uint8_t)({cnt}))", sz)

        if m in ("shld", "shrd"):
            sz = ops[0].size
            b = self.bits_suffix(sz)
            src = self.read_op(ops[1], sz)
            cnt = self.read_op(ops[2], 1)
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return f"{{ uint32_t _ea = {ea}; mem_wr{b}(ctx->mem, _ea, alu_{m}{b}(ctx, mem_rd{b}(ctx->mem, _ea), {src}, (uint8_t)({cnt}))); }}"
            return self.write_op(ops[0], f"alu_{m}{b}(ctx, {self.read_op(ops[0], sz)}, {src}, (uint8_t)({cnt}))", sz)

        # Bit test & scan
        if m in ("bt", "bts", "btr", "btc"):
            sz = ops[0].size
            b = self.bits_suffix(sz)
            bit = self.read_op(ops[1], sz)
            if ops[0].type == cx86.X86_OP_MEM:
                ea = self.mem_ea(ops[0])
                return f"alu_{m}_mem{b}(ctx, {ea}, (int32_t){bit});"
            if m == "bt":
                return f"(void)alu_bt{b}(ctx, {self.read_op(ops[0], sz)}, {bit});"
            return self.write_op(ops[0], f"alu_{m}{b}(ctx, {self.read_op(ops[0], sz)}, {bit})", sz)

        if m in ("bsf", "bsr"):
            sz = ops[0].size
            b = self.bits_suffix(sz)
            return f"{{ uint32_t _r = {self.read_op(ops[0], sz)}; if (alu_{m}{b}(ctx, {self.read_op(ops[1], sz)}, &_r)) {{ {self.write_op(ops[0], '_r', sz)} }} }}"

        # Multiply / Divide
        if m == "mul":
            b = self.bits_suffix(ops[0].size)
            return f"alu_mul{b}(ctx, {self.read_op(ops[0])});"
        if m == "imul":
            if len(ops) == 1:
                b = self.bits_suffix(ops[0].size)
                return f"alu_imul{b}_1(ctx, {self.read_op(ops[0])});"
            if len(ops) == 2:
                sz = ops[0].size
                b = self.bits_suffix(sz)
                return self.write_op(ops[0], f"alu_imul{b}(ctx, {self.read_op(ops[0], sz)}, {self.read_op(ops[1], sz)})", sz)
            if len(ops) == 3:
                sz = ops[0].size
                b = self.bits_suffix(sz)
                return self.write_op(ops[0], f"alu_imul{b}(ctx, {self.read_op(ops[1], sz)}, {self.read_op(ops[2], sz)})", sz)
        if m in ("div", "idiv"):
            b = self.bits_suffix(ops[0].size)
            return f"alu_{m}{b}(ctx, {self.read_op(ops[0])});"

        # Setcc
        if m in SETCC_PRED:
            return self.write_op(ops[0], f"({SETCC_PRED[m]}(ctx) ? 1u : 0u)", 1)

        # Control flow
        if m in JCC_PRED:
            tgt = ops[0].imm & 0xFFFFFFFF
            return f"if ({JCC_PRED[m]}(ctx)) {self.branch_target(tgt, entry, owned_set)}"
        if m == "jecxz":
            tgt = ops[0].imm & 0xFFFFFFFF
            return f"if (ctx->ecx == 0u) {self.branch_target(tgt, entry, owned_set)}"
        if m == "loop":
            tgt = ops[0].imm & 0xFFFFFFFF
            return f"if (--ctx->ecx != 0u) {self.branch_target(tgt, entry, owned_set)}"
        if m == "loope":
            tgt = ops[0].imm & 0xFFFFFFFF
            return f"if (--ctx->ecx != 0u && cc_zf(ctx)) {self.branch_target(tgt, entry, owned_set)}"
        if m == "loopne":
            tgt = ops[0].imm & 0xFFFFFFFF
            return f"if (--ctx->ecx != 0u && !cc_zf(ctx)) {self.branch_target(tgt, entry, owned_set)}"

        if m == "call":
            op0 = ops[0]
            if op0.type == cx86.X86_OP_IMM:
                tgt = op0.imm & 0xFFFFFFFF
                if tgt == self.static_setjmp_va:  # Statically linked MSVC _setjmp3
                    slot = self._guest_jumps
                    self._guest_jumps += 1
                    return (
                        f"push32(ctx, 0x{nxt:08x}u); sub_{tgt:06x}(ctx); "
                        f"guest_save_jump(ctx, &sites[{slot}], ctx->edx, 0x{nxt:08x}u); "
                        f"if (setjmp(sites[{slot}].host) != 0) {{ /* guest CRT restored ctx */ }}"
                    )
                if tgt in self.setjmp_thunks:
                    jidx = self._fn_setjmp_count
                    self._fn_setjmp_count += 1
                    return (
                        f"{{ int _jr = setjmp(_recomp_jb[{jidx}]); "
                        f"if (_jr == 0) {{ recomp_setjmp_save(ctx, mem_rd32(ctx->mem, ctx->esp), &_recomp_jb[{jidx}], 0x{nxt:08x}u); ctx->eax = 0u; }} "
                        f"else {{ recomp_setjmp_restore(ctx, _jr); }} }}"
                    )
                if tgt in self.func_entries:
                    return f"push32(ctx, 0x{nxt:08x}u); sub_{tgt:06x}(ctx);"
                return f"push32(ctx, 0x{nxt:08x}u); recomp_dispatch(ctx, 0x{tgt:08x}u);"
            if (
                op0.type == cx86.X86_OP_MEM
                and op0.mem.base == 0
                and op0.mem.index == 0
                and (op0.mem.disp & 0xFFFFFFFF) in self.iat_map
            ):
                disp_va = op0.mem.disp & 0xFFFFFFFF
                if disp_va in self.setjmp_iat_vas:
                    jidx = self._fn_setjmp_count
                    self._fn_setjmp_count += 1
                    return (
                        f"{{ int _jr = setjmp(_recomp_jb[{jidx}]); "
                        f"if (_jr == 0) {{ recomp_setjmp_save(ctx, mem_rd32(ctx->mem, ctx->esp), &_recomp_jb[{jidx}], 0x{nxt:08x}u); ctx->eax = 0u; }} "
                        f"else {{ recomp_setjmp_restore(ctx, _jr); }} }}"
                    )
                _, _, cname = self.iat_map[disp_va]
                return f"push32(ctx, 0x{nxt:08x}u); {cname}(ctx);"
            return f"{{ uint32_t _t = {self.read_op(op0, 4)}; push32(ctx, 0x{nxt:08x}u); recomp_dispatch(ctx, _t); }}"

        if m == "jmp":
            if va == self.static_longjmp_va:  # Final transfer from statically linked longjmp
                return "guest_resume_jump(ctx, ctx->edx, mem_rd32(ctx->mem, ctx->edx + 20)); return;"
            op0 = ops[0]
            if op0.type == cx86.X86_OP_IMM:
                tgt = op0.imm & 0xFFFFFFFF
                return self.branch_target(tgt, entry, owned_set)
            if (
                op0.type == cx86.X86_OP_MEM
                and op0.mem.base == 0
                and op0.mem.index == 0
                and (op0.mem.disp & 0xFFFFFFFF) in self.iat_map
            ):
                _, _, cname = self.iat_map[op0.mem.disp & 0xFFFFFFFF]
                return f"{cname}(ctx); return;"
            if va in self.jump_tables and op0.type == cx86.X86_OP_MEM and op0.mem.index != 0:
                _, tgts, bias = self.jump_tables[va]
                idx_reg = REG32_MAP[op0.mem.index]
                cases = []
                for idx, tgt in enumerate(tgts):
                    cval = (idx + bias) & 0xFFFFFFFF
                    cases.append(f"case 0x{cval:x}u: {self.branch_target(tgt, entry, owned_set)}")
                cases_str = " ".join(cases)
                ea = self.mem_ea(op0)
                return f"switch (ctx->{idx_reg}) {{ {cases_str} default: recomp_dispatch(ctx, mem_rd32(ctx->mem, {ea})); return; }}"
            return f"recomp_dispatch(ctx, {self.read_op(op0, 4)}); return;"

        if m in ("ret", "retn", "repz ret"):
            if ops:
                imm = ops[0].imm & 0xFFFF
                return f"(void)pop32(ctx); ctx->esp += {imm}u; return;"
            return "(void)pop32(ctx); return;"

        # String operations
        if m == "cld":
            return "ctx->eflags &= ~RECOMP_FLAG_DF;"
        if m == "std":
            return "ctx->eflags |= RECOMP_FLAG_DF;"
        if m == "movsb":
            return "op_movsb(ctx);"
        if m == "movsw":
            return "op_movsw(ctx);"
        if m == "movsd":
            return "op_movsd_str(ctx);"
        if m == "rep movsb":
            return "op_rep_movsb(ctx);"
        if m == "rep movsw":
            return "op_rep_movsw(ctx);"
        if m == "rep movsd":
            return "op_rep_movsd(ctx);"
        if m == "stosb":
            return "op_stosb(ctx);"
        if m == "stosw":
            return "op_stosw(ctx);"
        if m == "stosd":
            return "op_stosd(ctx);"
        if m == "rep stosb":
            return "op_rep_stosb(ctx);"
        if m == "rep stosw":
            return "op_rep_stosw(ctx);"
        if m == "rep stosd":
            return "op_rep_stosd(ctx);"
        if m == "lodsb":
            return "op_lodsb(ctx);"
        if m == "lodsw":
            return "op_lodsw(ctx);"
        if m == "lodsd":
            return "op_lodsd(ctx);"
        if m == "scasb":
            return "op_scasb(ctx);"
        if m == "scasd":
            return "op_scasd(ctx);"
        if m == "xlatb":
            return "ctx->eax = (ctx->eax & ~255u) | mem_rd8(ctx->mem, ctx->ebx + (ctx->eax & 255u));"
        if m == "repe cmpsw":
            return "op_repe_cmpsw(ctx);"
        if m == "fxam":
            return "fpu_fxam(ctx);"
        if m in ("fnstenv", "fldenv"):
            return f"fpu_{m}(ctx, {self.mem_ea(ops[0])});"
        if m == "cmpsb":
            return "op_cmpsb(ctx);"
        if m == "cmpsd":
            return "op_cmpsd(ctx);"
        if m == "repne scasb":
            return "op_repne_scasb(ctx);"
        if m == "repne scasd":
            return "op_repne_scasd(ctx);"
        if m == "repe cmpsb":
            return "op_repe_cmpsb(ctx);"
        if m == "repe cmpsd":
            return "op_repe_cmpsd(ctx);"

        # x87 FPU constants & loads/stores
        if m == "fldz":
            return "fpu_push(ctx, 0.0);"
        if m == "fld1":
            return "fpu_push(ctx, 1.0);"
        if m == "fldpi":
            return "fpu_push(ctx, 3.14159265358979323846);"
        if m == "fldln2":
            return "fpu_push(ctx, 0.69314718055994530942);"
        if m == "fldlg2":
            return "fpu_push(ctx, 0.30102999566398119521);"
        if m == "fldl2e":
            return "fpu_push(ctx, 1.44269504088896340736);"
        if m == "fldl2t":
            return "fpu_push(ctx, 3.32192809488736234787);"
        if m == "fld":
            if ops[0].type == cx86.X86_OP_REG:
                idx = ST_REG_MAP[ops[0].reg]
                return f"{{ double _v = *fpu_st(ctx, {idx}); fpu_push(ctx, _v); }}"
            return f"fpu_push(ctx, {self.read_fpu_mem(ops[0])});"
        if m == "fild":
            return f"fpu_push(ctx, {self.read_fpu_int(ops[0])});"
        if m in ("fst", "fstp"):
            pop_s = " (void)fpu_pop(ctx);" if m == "fstp" else ""
            if ops[0].type == cx86.X86_OP_REG:
                idx = ST_REG_MAP[ops[0].reg]
                if idx == 0 and m == "fstp":
                    return "(void)fpu_pop(ctx);"
                return f"*fpu_st(ctx, {idx}) = *fpu_st(ctx, 0);{pop_s}"
            ea = self.mem_ea(ops[0])
            if ops[0].size == 4:
                return f"mem_wr_f32(ctx->mem, {ea}, (float)*fpu_st(ctx, 0));{pop_s}"
            if ops[0].size == 8:
                return f"mem_wr_f64(ctx->mem, {ea}, *fpu_st(ctx, 0));{pop_s}"
            if ops[0].size == 10:
                return f"mem_wr_f64_to_f80(ctx->mem, {ea}, *fpu_st(ctx, 0));{pop_s}"
            raise ValueError(f"unsupported {m} size {ops[0].size}")
        if m in ("fist", "fistp"):
            pop_s = " (void)fpu_pop(ctx);" if m == "fistp" else ""
            ea = self.mem_ea(ops[0])
            if ops[0].size == 2:
                return f"mem_wr16(ctx->mem, {ea}, (uint16_t)fpu_to_i16(ctx, *fpu_st(ctx, 0)));{pop_s}"
            if ops[0].size == 4:
                return f"mem_wr32(ctx->mem, {ea}, (uint32_t)fpu_to_i32(ctx, *fpu_st(ctx, 0)));{pop_s}"
            if ops[0].size == 8:
                return f"mem_wr64(ctx->mem, {ea}, (uint64_t)fpu_to_i64(ctx, *fpu_st(ctx, 0)));{pop_s}"
            raise ValueError(f"unsupported {m} size {ops[0].size}")
        if m == "fxch":
            if len(ops) >= 2:
                idx = ST_REG_MAP[ops[1].reg]
            elif len(ops) == 1:
                idx = ST_REG_MAP[ops[0].reg]
            else:
                idx = 1
            return f"{{ double _t = *fpu_st(ctx, 0); *fpu_st(ctx, 0) = *fpu_st(ctx, {idx}); *fpu_st(ctx, {idx}) = _t; }}"
        if m in FCMOV_PRED:
            idx = ST_REG_MAP[ops[1].reg] if len(ops) >= 2 else ST_REG_MAP[ops[0].reg]
            return f"if ({FCMOV_PRED[m]}(ctx)) *fpu_st(ctx, 0) = *fpu_st(ctx, {idx});"
        if m == "fchs":
            return "*fpu_st(ctx, 0) = -(*fpu_st(ctx, 0));"
        if m == "fabs":
            return "*fpu_st(ctx, 0) = fabs(*fpu_st(ctx, 0));"
        if m == "fsqrt":
            return "*fpu_st(ctx, 0) = sqrt(*fpu_st(ctx, 0));"
        if m == "fsin":
            return "*fpu_st(ctx, 0) = sin(*fpu_st(ctx, 0));"
        if m == "fcos":
            return "*fpu_st(ctx, 0) = cos(*fpu_st(ctx, 0));"
        if m == "fsincos":
            return "{ double _a = *fpu_st(ctx, 0); *fpu_st(ctx, 0) = sin(_a); fpu_push(ctx, cos(_a)); }"
        if m == "fptan":
            return "{ *fpu_st(ctx, 0) = tan(*fpu_st(ctx, 0)); fpu_push(ctx, 1.0); }"
        if m == "fpatan":
            return "{ double _x = fpu_pop(ctx); *fpu_st(ctx, 0) = atan2(*fpu_st(ctx, 0), _x); }"
        if m == "f2xm1":
            return "*fpu_st(ctx, 0) = exp2(*fpu_st(ctx, 0)) - 1.0;"
        if m == "fyl2x":
            return "{ double _x = fpu_pop(ctx); *fpu_st(ctx, 0) *= log2(_x); }"
        if m == "fyl2xp1":
            return "{ double _x = fpu_pop(ctx); *fpu_st(ctx, 0) *= log2(_x + 1.0); }"
        if m == "fscale":
            return "*fpu_st(ctx, 0) = ldexp(*fpu_st(ctx, 0), (int)trunc(*fpu_st(ctx, 1)));"
        if m == "fprem":
            return "fpu_prem(ctx, false);"
        if m == "fprem1":
            return "fpu_prem(ctx, true);"
        if m == "frndint":
            return "*fpu_st(ctx, 0) = fpu_round_cw(ctx, *fpu_st(ctx, 0));"
        if m == "ftst":
            return "fpu_cmp(ctx, *fpu_st(ctx, 0), 0.0);"
        if m in ("fnstsw", "fstsw"):
            return self.write_op(ops[0], "fpu_fnstsw(ctx)", 2)
        if m in ("fnstcw", "fstcw"):
            return f"mem_wr16(ctx->mem, {self.mem_ea(ops[0])}, ctx->fpu_cw);"
        if m == "fldcw":
            return f"ctx->fpu_cw = mem_rd16(ctx->mem, {self.mem_ea(ops[0])});"
        if m in ("fnclex", "fclex"):
            return "ctx->fpu_sw &= 0x7F00u;"
        if m in ("fninit", "finit"):
            return "ctx->st_top = 0; ctx->fpu_tags = 0xffff; ctx->fpu_cw = 0x037Fu; ctx->fpu_sw = 0;"
        if m in ("fnsave", "fsave"):
            return f"fpu_fsave(ctx, {self.mem_ea(ops[0])});"
        if m == "frstor":
            return f"fpu_frstor(ctx, {self.mem_ea(ops[0])});"
        if m == "ffree":
            return "/* ffree */"
        if m == "fdecstp":
            return "ctx->st_top = (ctx->st_top - 1) & 7;"
        if m == "fincstp":
            return "ctx->st_top = (ctx->st_top + 1) & 7;"

        # x87 arithmetic
        if m in ("fadd", "faddp", "fsub", "fsubp", "fsubr", "fsubrp", "fmul", "fmulp", "fdiv", "fdivp", "fdivr", "fdivrp"):
            pop_s = " (void)fpu_pop(ctx);" if m.endswith("p") else ""
            base = m[:-1] if m.endswith("p") else m
            if len(ops) == 0:
                di, si = 1, 0
            elif len(ops) == 1:
                if ops[0].type == cx86.X86_OP_MEM:
                    rhs = self.read_fpu_mem(ops[0])
                    if base == "fadd":
                        return f"*fpu_st(ctx, 0) += {rhs};{pop_s}"
                    if base == "fsub":
                        return f"*fpu_st(ctx, 0) -= {rhs};{pop_s}"
                    if base == "fsubr":
                        return f"*fpu_st(ctx, 0) = ({rhs}) - *fpu_st(ctx, 0);{pop_s}"
                    if base == "fmul":
                        return f"*fpu_st(ctx, 0) *= {rhs};{pop_s}"
                    if base == "fdiv":
                        return f"*fpu_st(ctx, 0) /= {rhs};{pop_s}"
                    if base == "fdivr":
                        return f"*fpu_st(ctx, 0) = ({rhs}) / *fpu_st(ctx, 0);{pop_s}"
                else:
                    reg_idx = ST_REG_MAP[ops[0].reg]
                    if insn.bytes[0] == 0xD8:
                        di, si = 0, reg_idx
                    else:
                        di, si = reg_idx, 0
            else:
                di = ST_REG_MAP[ops[0].reg]
                si = ST_REG_MAP[ops[1].reg]
            if base == "fadd":
                return f"*fpu_st(ctx, {di}) += *fpu_st(ctx, {si});{pop_s}"
            if base == "fsub":
                return f"*fpu_st(ctx, {di}) -= *fpu_st(ctx, {si});{pop_s}"
            if base == "fsubr":
                return f"*fpu_st(ctx, {di}) = *fpu_st(ctx, {si}) - *fpu_st(ctx, {di});{pop_s}"
            if base == "fmul":
                return f"*fpu_st(ctx, {di}) *= *fpu_st(ctx, {si});{pop_s}"
            if base == "fdiv":
                return f"*fpu_st(ctx, {di}) /= *fpu_st(ctx, {si});{pop_s}"
            if base == "fdivr":
                return f"*fpu_st(ctx, {di}) = *fpu_st(ctx, {si}) / *fpu_st(ctx, {di});{pop_s}"

        if m in ("fiadd", "fisub", "fisubr", "fimul", "fidiv", "fidivr"):
            rhs = self.read_fpu_int(ops[0])
            if m == "fiadd":
                return f"*fpu_st(ctx, 0) += {rhs};"
            if m == "fisub":
                return f"*fpu_st(ctx, 0) -= {rhs};"
            if m == "fisubr":
                return f"*fpu_st(ctx, 0) = ({rhs}) - *fpu_st(ctx, 0);"
            if m == "fimul":
                return f"*fpu_st(ctx, 0) *= {rhs};"
            if m == "fidiv":
                return f"*fpu_st(ctx, 0) /= {rhs};"
            if m == "fidivr":
                return f"*fpu_st(ctx, 0) = ({rhs}) / *fpu_st(ctx, 0);"

        if m in ("fcom", "fcomp", "fucom", "fucomp"):
            pop_s = " (void)fpu_pop(ctx);" if m.endswith("p") else ""
            if len(ops) == 0:
                rhs = "*fpu_st(ctx, 1)"
            elif ops[0].type == cx86.X86_OP_REG:
                rhs = f"*fpu_st(ctx, {ST_REG_MAP[ops[0].reg]})"
            else:
                rhs = self.read_fpu_mem(ops[0])
            return f"fpu_cmp(ctx, *fpu_st(ctx, 0), {rhs});{pop_s}"

        if m in ("fcompp", "fucompp"):
            return "fpu_cmp(ctx, *fpu_st(ctx, 0), *fpu_st(ctx, 1)); (void)fpu_pop(ctx); (void)fpu_pop(ctx);"

        if m in ("ficom", "ficomp"):
            pop_s = " (void)fpu_pop(ctx);" if m.endswith("p") else ""
            return f"fpu_cmp(ctx, *fpu_st(ctx, 0), {self.read_fpu_int(ops[0])});{pop_s}"

        if m in ("fcomi", "fcomip", "fcompi", "fucomi", "fucomip", "fucompi"):
            pop_s = " (void)fpu_pop(ctx);" if (m.endswith("p") or m.endswith("pi")) else ""
            idx = ST_REG_MAP[ops[1].reg] if len(ops) >= 2 else ST_REG_MAP[ops[0].reg]
            return f"fpu_cmpi(ctx, *fpu_st(ctx, 0), *fpu_st(ctx, {idx}));{pop_s}"

        self.unhandled[m] += 1
        return f'recomp_unimplemented(ctx, 0x{va:08x}u, "UNHANDLED {m} {insn.op_str}");'

    def lift_function(self, entry: int) -> Tuple[str, int]:
        if entry in self.return_const_vas:
            val = self.return_const_vas[entry]
            return (
                f"void sub_{entry:06x}(CpuContext* ctx) {{\n"
                f"    ctx->eax = 0x{val & 0xFFFFFFFF:08x}u;\n"
                f"    (void)pop32(ctx);\n"
                f"    return;\n"
                f"}}",
                1,
            )
        vas, labels = collect_function_blocks(
            entry,
            self.text_lo,
            self.text_hi,
            self.insn_size,
            self.branch_info,
            self.func_entries,
            self.jump_tables,
            self.iat_map,
        )
        owned_set = set(vas)
        self._fn_setjmp_count = 0
        self._guest_jumps = 0
        lines: List[str] = [f"void sub_{entry:06x}(CpuContext* ctx) {{"]
        body_lines: List[str] = []
        if vas and vas[0] != entry:
            labels.add(entry)
            body_lines.append(f"    goto L_{entry:06x};")

        # Ensure every fallthrough goto target inside owned_set has a label emitted
        for idx, va in enumerate(vas):
            binfo = self.branch_info.get(va)
            if binfo is None or binfo[0] == 2:
                nxt = va + self.insn_size[va - self.text_lo]
                next_emitted = vas[idx + 1] if (idx + 1 < len(vas)) else None
                if next_emitted != nxt and nxt in owned_set:
                    labels.add(nxt)

        for idx, va in enumerate(vas):
            roff = va - self.text_lo
            sz = self.insn_size[roff]
            insn = next(self.md.disasm(self.tdata_mv[roff : roff + sz], va, count=1))
            if va in labels:
                body_lines.append(f"L_{va:06x}:")
            try:
                stmt = self.lift_insn(insn, entry, owned_set)
            except ValueError as exc:
                self.unhandled[f"{insn.mnemonic}({exc})"] += 1
                stmt = f'recomp_unimplemented(ctx, 0x{va:08x}u, "UNHANDLED {insn.mnemonic} {insn.op_str}");'
            body_lines.append(f"    {stmt} /* 0x{va:06x}: {insn.mnemonic} {insn.op_str} */")

            m = insn.mnemonic
            if m not in ("ret", "retn", "retf", "repz ret", "jmp", "int3", "ud2", "iretd", "hlt"):
                nxt = va + insn.size
                next_emitted = vas[idx + 1] if (idx + 1 < len(vas)) else None
                if next_emitted != nxt:
                    if nxt in owned_set:
                        body_lines.append(f"    goto L_{nxt:06x};")
                    elif nxt in self.func_entries:
                        body_lines.append(f"    sub_{nxt:06x}(ctx); return;")
                    else:
                        body_lines.append(f"    recomp_dispatch(ctx, 0x{nxt:08x}u); return;")

        if self._guest_jumps:
            # The wrapper owns the jump buffers so all exits restore the parent
            # chain, including indirect tail calls and early returns.
            lines = [
                f"static void jump_body_{entry:x}(CpuContext* ctx, GuestJump* sites);",
                f"void sub_{entry:06x}(CpuContext* ctx) {{",
                "    GuestJump* parent = ctx->jumps;",
                f"    GuestJump sites[{self._guest_jumps}];",
                f"    jump_body_{entry:x}(ctx, sites);",
                "    ctx->jumps = parent;",
                "}",
                f"static void jump_body_{entry:x}(CpuContext* ctx, GuestJump* sites) {{",
            ]
        if self._fn_setjmp_count > 0:
            lines.append(f"    jmp_buf _recomp_jb[{self._fn_setjmp_count}];")
        lines.extend(body_lines)
        lines.append("}")
        code = "\n".join(lines)
        if entry in self.hook_vas:
            sig = f"void sub_{entry:06x}(CpuContext* ctx)"
            orig_sig = f"static void sub_{entry:06x}_orig(CpuContext* ctx)"
            code = (
                f"{orig_sig};\n"
                f"{sig} {{\n"
                f"    if (recomp_cheat_hook(ctx, 0x{entry:08x}u, sub_{entry:06x}_orig)) return;\n"
                f"    sub_{entry:06x}_orig(ctx);\n"
                f"}}\n"
                + code.replace(sig, orig_sig, 1)
            )
        return code, len(vas)


def lift_module(
    pe,
    module,
    out_dir,
    seeds,
    slots,
    num_tus,
    prefix="dd2",
    static_setjmp_va=0x1009C0B4,
    static_longjmp_va=0x1009C0AD,
    return_const_vas=None,
    hook_vas=None,
):
    disc = discover_image(pe, seeds)
    missing = (seeds | {disc["oep"]}) - disc["func_entries"]
    if missing:
        raise ValueError(f"Missing {module} entry points: {sorted(missing)}")
    lifter = Lifter(
        disc,
        static_setjmp_va=static_setjmp_va,
        static_longjmp_va=static_longjmp_va,
        return_const_vas=return_const_vas,
        hook_vas=hook_vas,
    )
    image = bytearray(pe.get_memory_mapped_image())
    image.extend(bytes(pe.OPTIONAL_HEADER.SizeOfImage - len(image)))
    base = pe.OPTIONAL_HEADER.ImageBase
    # Windows imports dispatch through their slot addresses until shims bind them.
    for address in disc["iat_map"]:
        target = slots[address]["target"] if address in slots else address
        struct.pack_into("<I", image, address - base, target)
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "image.bin").write_bytes(image)
    sorted_entries = sorted(disc["func_entries"])
    os.makedirs(out_dir, exist_ok=True)

    # Emit recomp_decls.h
    decls_lines = [
        "#ifndef DD2_RECOMP_DECLS_H",
        "#define DD2_RECOMP_DECLS_H",
        '#include "recomp_runtime.h"',
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        f"#define RECOMP_OEP_VA 0x{disc['oep']:08x}u",
        f"static inline void recomp_call_oep(CpuContext* ctx) {{ recomp_dispatch(ctx, RECOMP_OEP_VA); }}",
    ]
    for va in sorted_entries:
        decls_lines.append(f"void sub_{va:06x}(CpuContext* ctx);")
    decls_lines += ["#ifdef __cplusplus", "}", "#endif", "#endif"]
    with open(os.path.join(out_dir, "recomp_decls.h"), "w", encoding="utf-8") as f:
        f.write("\n".join(decls_lines) + "\n")

    # Emit recomp_imports.h & recomp_imports.c
    imp_h = [
        "#ifndef DD2_RECOMP_IMPORTS_H",
        "#define DD2_RECOMP_IMPORTS_H",
        '#include "recomp_runtime.h"',
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
    ]
    imp_c = ['#include "recomp_imports.h"', ""]
    manifest_imports = []
    for iat_va in sorted(disc["iat_map"]):
        dll, sym, cname = disc["iat_map"][iat_va]
        imp_h.append(f"void {cname}(CpuContext* ctx); /* 0x{iat_va:08x} {dll}!{sym} */")
        imp_c.append(f"void {cname}(CpuContext* ctx) {{")
        if iat_va in slots:
            if slots[iat_va]["kind"] == "code":
                imp_c.append(f"    recomp_dispatch(ctx, mem_rd32(ctx->mem, 0x{iat_va:08x}u));")
            else:
                imp_c.append(f'    recomp_unimplemented(ctx, 0x{iat_va:08x}u, "call to data");')
        else:
            imp_c.append(f'    recomp_import_call(ctx, 0x{iat_va:08x}u, "{dll}", "{sym}");')
        imp_c.append("}")
        manifest_imports.append({"iat_va": hex(iat_va), "dll": dll, "sym": sym, "c_name": cname})
    imp_h += ["#ifdef __cplusplus", "}", "#endif", "#endif"]
    with open(os.path.join(out_dir, "recomp_imports.h"), "w", encoding="utf-8") as f:
        f.write("\n".join(imp_h) + "\n")
    with open(os.path.join(out_dir, "recomp_imports.c"), "w", encoding="utf-8") as f:
        f.write("\n".join(imp_c) + "\n")

    # Emit NUM_TUS deterministic translation units
    tu_chunks: List[List[int]] = [[] for _ in range(num_tus)]
    for i, va in enumerate(sorted_entries):
        tu_chunks[(i * num_tus) // max(1, len(sorted_entries))].append(va)

    total_emitted_insns = 0
    for tu_idx, chunk in enumerate(tu_chunks):
        tu_lines = [
            f"/* Generated by tools/lift.py — TU {tu_idx:02d}/{num_tus:02d} ({len(chunk)} functions) */",
            '#include "recomp_decls.h"',
            '#include "recomp_imports.h"',
            "",
        ]
        for va in chunk:
            code, cnt = lifter.lift_function(va)
            total_emitted_insns += cnt
            tu_lines.append(code)
            tu_lines.append("")
        with open(os.path.join(out_dir, f"recomp_{tu_idx:02d}.c"), "w", encoding="utf-8") as f:
            f.write("\n".join(tu_lines))

    # Emit recomp_dispatch.c (binary-search table for large binaries so Clang compiles in <1s)
    all_entries = [(va, f"sub_{va:06x}") for va in sorted_entries]
    for iat_va in sorted(disc["iat_map"]):
        _, _, cname = disc["iat_map"][iat_va]
        all_entries.append((iat_va, cname))
    all_entries.sort(key=lambda item: item[0])

    if len(all_entries) > 8192:
        disp_lines = [
            '#include "recomp_decls.h"',
            '#include "recomp_imports.h"',
            "",
            "typedef struct { uint32_t va; void (*fn)(CpuContext*); } DispatchEntry;",
            "static const DispatchEntry k_dispatch[] = {",
        ]
        for va, fn in all_entries:
            disp_lines.append(f"    {{ 0x{va:08x}u, {fn} }},")
        disp_lines += [
            "};",
            "",
            f"void {prefix}_{module}_dispatch(CpuContext* ctx, uint32_t va) {{",
            f"    uint32_t lo = 0, hi = {len(all_entries)}u;",
            "    while (lo < hi) {",
            "        uint32_t mid = lo + ((hi - lo) >> 1);",
            "        uint32_t mva = k_dispatch[mid].va;",
            "        if (mva == va) { k_dispatch[mid].fn(ctx); return; }",
            "        if (mva < va) lo = mid + 1u;",
            "        else hi = mid;",
            "    }",
            "    recomp_dispatch_external(ctx, va);",
            "}",
        ]
    else:
        disp_lines = [
            '#include "recomp_decls.h"',
            '#include "recomp_imports.h"',
            "",
            f"void {prefix}_{module}_dispatch(CpuContext* ctx, uint32_t va) {{",
            "    switch (va) {",
        ]
        for va in sorted_entries:
            disp_lines.append(f"        case 0x{va:08x}u: sub_{va:06x}(ctx); return;")
        for iat_va in sorted(disc["iat_map"]):
            _, _, cname = disc["iat_map"][iat_va]
            disp_lines.append(f"        case 0x{iat_va:08x}u: {cname}(ctx); return;")
        disp_lines += [
            "        default: recomp_dispatch_external(ctx, va); return;",
            "    }",
            "}",
        ]
    with open(os.path.join(out_dir, "recomp_dispatch.c"), "w", encoding="utf-8") as f:
        f.write("\n".join(disp_lines) + "\n")

    manifest = {
        "image_base": base,
        "image_size": len(image),
        "oep": hex(disc["oep"]),
        "functions": len(sorted_entries),
        "emitted_instructions": total_emitted_insns,
        "tus": num_tus,
        "simd_emitted": dict(lifter.simd_emitted),
        "unhandled_mnemonics": dict(lifter.unhandled),
        "imports": manifest_imports,
    }
    with open(os.path.join(out_dir, "recomp_manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)

    if lifter.unhandled:
        raise RuntimeError(f"Unhandled x86 mnemonics encountered: {dict(lifter.unhandled)}")
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path)
    parser.add_argument("-o", "--out", type=Path, required=True)
    args = parser.parse_args()
    _, targets = inspect_edition(args.gamefiles)
    exe = pefile.PE(str(args.gamefiles / "dinerdash2.exe"))
    dll = pefile.PE(str(args.gamefiles / "pflib.dll"))
    slots = {item["slot"]: item for item in bindings(exe, dll)}
    args.out.mkdir(parents=True, exist_ok=True)
    header = ["#pragma once"]
    dd2_exe_hooks = {
        0x00428620,  # TParty::LoseHeart (Freeze Patience)
        0x0042AB80,  # TPath::Advance (Turbo Flo)
        0x00414500,  # TOrder::Update (Instant Cook)
        0x0040D240,  # TDrinkStation::Update (Instant Refills)
        0x00430660,  # TScoreManager::AddScore (2x Score & Tips)
        0x00431E30,  # GetNumUnlockedLevels (Unlock All)
        0x00431E80,  # GetBonusLevelsUnlocked (Unlock All)
    }
    for module, image, seeds, imports, hooks in (
        ("exe", exe, set(), slots, dd2_exe_hooks),
        ("dll", dll, set(targets), {}, None),
    ):
        result = lift_module(image, module, args.out / module, seeds, imports, NUM_TUS, hook_vas=hooks)
        for key in ("image_base", "image_size"):
            header.append(f"#define DD2_{module.upper()}_{key.upper()} 0x{result[key]:08x}u")
        header.append(f"#define DD2_{module.upper()}_ENTRY {result['oep']}u")
        print(f"{module}: {result['functions']} functions, {result['emitted_instructions']} instructions, "
              f"{sum(result['simd_emitted'].values())} vector operations", flush=True)
    (args.out / "dd2_images.h").write_text("\n".join(header) + "\n")
    (args.out / "bindings.json").write_text(json.dumps(list(slots.values()), indent=2) + "\n")


if __name__ == "__main__":
    main()
