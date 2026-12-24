#!/usr/bin/env python3
"""Macromedia Director MX 2004 (D10) Afterburner (XFIR/FGDM/FGDC) parser."""

from __future__ import annotations

import glob
import os
import struct
import zlib
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple


MAIN_MOVIE_EXE_OFFSET = 0x1B28E


def read_varint(buf: bytes, pos: int) -> Tuple[int, int]:
    val = 0
    while True:
        b = buf[pos]
        pos += 1
        val = (val << 7) | (b & 0x7F)
        if not (b & 0x80):
            return val, pos


@dataclass
class AbmpEntry:
    res_id: int
    tag: str
    offset: int
    comp_size: int
    uncomp_size: int
    comp_type: int


@dataclass
class CastMemberInfo:
    res_id: int
    member_num: int
    cast_type: int
    name: str
    script_id: int = 0
    info_raw: bytes = b""
    specific_raw: bytes = b""


@dataclass
class LingoHandler:
    name: str
    name_id: int
    vector_pos: int
    arg_names: List[str]
    local_names: List[str]
    global_names: List[str]
    bytecode: bytes


@dataclass
class LingoScript:
    res_id: int
    script_num: int
    script_flags: int
    cast_id: int
    factory_name: str
    cast_name: str
    cast_member_num: int
    property_names: List[str]
    global_names: List[str]
    literals: List[Tuple[str, object]]
    handlers: List[LingoHandler]
    names: List[str]


class AfterburnerFile:
    """Parses a Director 7-10 Afterburner .dcr/.cct container (or embedded movie)."""

    def __init__(self, data: bytes, offset: int = 0, source_name: str = ""):
        self.data = data
        self.offset = offset
        self.source_name = source_name
        magic = data[offset : offset + 4]
        if magic not in (b"XFIR", b"RIFX"):
            raise ValueError(f"{source_name}: bad magic {magic!r} at {hex(offset)}")
        self.le = magic == b"XFIR"
        self.size = struct.unpack_from("<I" if self.le else ">I", data, offset + 4)[0]
        self.codec = self._tag(offset + 8)
        if self.codec not in ("FGDM", "FGDC"):
            raise ValueError(f"{source_name}: unsupported codec {self.codec!r}")

        pos = offset + 12
        end = min(len(data), offset + 8 + self.size)
        self.abmp: Dict[int, AbmpEntry] = {}
        self.fgei_offset: Optional[int] = None
        self.fcdr_guids: List[bytes] = []

        while pos + 8 <= end:
            tag = self._tag(pos)
            pos += 4
            clen, pos = read_varint(data, pos)
            if tag == "FGEI":
                self.fgei_offset = pos
                break
            cdata = data[pos : pos + clen]
            pos += clen
            if tag == "Fcdr":
                raw = zlib.decompress(cdata)
                cnt = struct.unpack_from(">H", raw, 0)[0]
                self.fcdr_guids = [raw[2 + i * 16 : 2 + (i + 1) * 16] for i in range(cnt)]
            elif tag == "ABMP":
                p = 0
                _, p = read_varint(cdata, p)
                _, p = read_varint(cdata, p)
                raw = zlib.decompress(cdata[p:])
                rp = 0
                _, rp = read_varint(raw, rp)
                _, rp = read_varint(raw, rp)
                num_res, rp = read_varint(raw, rp)
                for _ in range(num_res):
                    rid, rp = read_varint(raw, rp)
                    off, rp = read_varint(raw, rp)
                    csz, rp = read_varint(raw, rp)
                    usz, rp = read_varint(raw, rp)
                    ctype, rp = read_varint(raw, rp)
                    rtag_b = raw[rp : rp + 4]
                    rtag = rtag_b[::-1].decode("latin1") if self.le else rtag_b.decode("latin1")
                    rp += 4
                    self.abmp[rid] = AbmpEntry(rid, rtag, off, csz, usz, ctype)

        self.ils: Dict[int, bytes] = {}
        if 2 in self.abmp and self.fgei_offset is not None:
            e = self.abmp[2]
            raw_ils = zlib.decompress(data[self.fgei_offset + e.offset : self.fgei_offset + e.offset + e.comp_size])
            rp = 0
            while rp < len(raw_ils):
                rid, rp = read_varint(raw_ils, rp)
                ent = self.abmp[rid]
                self.ils[rid] = raw_ils[rp : rp + ent.comp_size]
                rp += ent.comp_size

    def _tag(self, p: int) -> str:
        t = self.data[p : p + 4]
        return t[::-1].decode("latin1") if self.le else t.decode("latin1")

    def raw_container_bytes(self) -> bytes:
        return self.data[self.offset : self.offset + 8 + self.size]

    def get_chunk(self, rid: int) -> Tuple[str, bytes]:
        ent = self.abmp[rid]
        if rid in self.ils:
            return ent.tag, self.ils[rid]
        assert self.fgei_offset is not None
        raw = self.data[self.fgei_offset + ent.offset : self.fgei_offset + ent.offset + ent.comp_size]
        if ent.comp_type == 0:
            raw = zlib.decompress(raw)
        return ent.tag, raw

    def by_tag(self, tag: str) -> List[Tuple[int, bytes]]:
        return [(rid, self.get_chunk(rid)[1]) for rid, e in self.abmp.items() if e.tag == tag]

    def parse_key_table(self) -> List[Tuple[int, int, str]]:
        """Returns list of (section_id, cast_id, tag)."""
        out: List[Tuple[int, int, str]] = []
        endc = "<" if self.le else ">"
        for _, kraw in self.by_tag("KEY*"):
            esize, _, _, ucnt = struct.unpack_from(endc + "HHII", kraw, 0)
            for i in range(ucnt):
                sec_id, cast_id, tag_b = struct.unpack_from(endc + "II4s", kraw, 12 + i * esize)
                tag = tag_b[::-1].decode("latin1") if self.le else tag_b.decode("latin1")
                out.append((sec_id, cast_id, tag))
        return out

    def parse_cast_order(self) -> Dict[int, int]:
        """Maps CASt chunk rid -> 1-based member slot number (from CAS*)."""
        mapping: Dict[int, int] = {}
        # Also read MCsL/Cinf minMember if present; for external casts minMember is 1.
        for _, raw in self.by_tag("CAS*"):
            cnt = len(raw) // 4
            ids = struct.unpack_from(f">{cnt}I", raw, 0)
            for idx, cid in enumerate(ids):
                if cid != 0 and cid not in mapping:
                    mapping[cid] = idx + 1
        return mapping

    def parse_cast_member(self, rid: int, raw: bytes, member_num: int = 0) -> CastMemberInfo:
        ctype, info_len, spec_len = struct.unpack_from(">III", raw, 0)
        info = raw[12 : 12 + info_len]
        spec = raw[12 + info_len : 12 + info_len + spec_len]
        name = ""
        script_id = 0
        if len(info) >= 20:
            toff = struct.unpack_from(">I", info, 0)[0]
            # scriptId in Director 5+ CASt info header is at offset 16 (u32)
            script_id = struct.unpack_from(">I", info, 16)[0]
            if toff + 2 <= len(info):
                icnt = struct.unpack_from(">H", info, toff)[0]
                if icnt >= 2 and toff + 2 + (icnt + 1) * 4 <= len(info):
                    offs = struct.unpack_from(f">{icnt + 1}I", info, toff + 2)
                    base_d = toff + 2 + (icnt + 1) * 4
                    s0, s1 = offs[1], offs[2]
                    if base_d + s1 <= len(info) and s1 > s0:
                        plen = info[base_d + s0]
                        name = info[base_d + s0 + 1 : base_d + s0 + 1 + plen].decode("latin1", errors="replace")
        return CastMemberInfo(
            res_id=rid,
            member_num=member_num,
            cast_type=ctype,
            name=name,
            script_id=script_id,
            info_raw=info,
            specific_raw=spec,
        )

    def parse_lnam(self, raw: bytes) -> List[str]:
        names_off, name_cnt = struct.unpack_from(">HH", raw, 16)
        pos = names_off
        names: List[str] = []
        for _ in range(name_cnt):
            slen = raw[pos]
            pos += 1
            names.append(raw[pos : pos + slen].decode("latin1", errors="replace"))
            pos += slen
        return names

    def parse_lctx_map(self) -> Tuple[Dict[int, int], Dict[int, List[str]]]:
        """Returns (lscr_rid -> lctx_rid, lctx_rid -> names list)."""
        keys = self.parse_key_table()
        lctx_to_lnam: Dict[int, int] = {}
        for sec_id, cast_id, tag in keys:
            if tag == "Lnam":
                lctx_to_lnam[cast_id] = sec_id

        lscr_to_lctx: Dict[int, int] = {}
        lctx_names: Dict[int, List[str]] = {}
        for lctx_rid, raw in self.by_tag("LctX"):
            # Header: unk(8), entryCount(4), entryCount2(4), entriesOffset(2), ... lnamSectionID at offset 36 (i32)
            ecnt = struct.unpack_from(">I", raw, 8)[0]
            eoff = struct.unpack_from(">H", raw, 16)[0]
            lnam_id = struct.unpack_from(">i", raw, 36)[0]
            if lnam_id > 0 and lnam_id in self.abmp:
                lctx_names[lctx_rid] = self.parse_lnam(self.get_chunk(lnam_id)[1])
            elif lctx_rid in lctx_to_lnam and lctx_to_lnam[lctx_rid] in self.abmp:
                lctx_names[lctx_rid] = self.parse_lnam(self.get_chunk(lctx_to_lnam[lctx_rid])[1])
            else:
                lnams = self.by_tag("Lnam")
                lctx_names[lctx_rid] = max((self.parse_lnam(r) for _, r in lnams), key=len, default=[])

            for i in range(ecnt):
                # Each LctX entry is 12 bytes: unk(4), sectionID(i32), unk(2), unk(2)
                sec_id = struct.unpack_from(">i", raw, eoff + i * 12 + 4)[0]
                if sec_id > 0:
                    lscr_to_lctx[sec_id] = lctx_rid
        return lscr_to_lctx, lctx_names

    def parse_all_scripts(self) -> List[LingoScript]:
        lscr_to_lctx, lctx_names = self.parse_lctx_map()
        fallback_names = max((self.parse_lnam(r) for _, r in self.by_tag("Lnam")), key=len, default=[])
        cast_order = self.parse_cast_order()

        # Map script_id (1-based index in LctX or CASt info scriptId) and CASt -> Lscr
        cast_by_script_id: Dict[int, CastMemberInfo] = {}
        cast_by_rid: Dict[int, CastMemberInfo] = {}
        for rid, raw in self.by_tag("CASt"):
            cm = self.parse_cast_member(rid, raw, cast_order.get(rid, 0))
            cast_by_rid[rid] = cm
            if cm.cast_type == 11 and cm.script_id > 0:
                cast_by_script_id[cm.script_id] = cm

        # Also check KEY* for direct Lscr -> CASt linkage
        lscr_to_cast: Dict[int, CastMemberInfo] = {}
        for sec_id, cast_id, tag in self.parse_key_table():
            if tag == "Lscr" and cast_id in cast_by_rid:
                lscr_to_cast[sec_id] = cast_by_rid[cast_id]

        scripts: List[LingoScript] = []
        for rid, raw in self.by_tag("Lscr"):
            lctx_rid = lscr_to_lctx.get(rid)
            names = lctx_names.get(lctx_rid, fallback_names) if lctx_rid is not None else fallback_names

            script_num = struct.unpack_from(">H", raw, 0x12)[0]
            script_flags = struct.unpack_from(">I", raw, 0x26)[0]
            cast_id = struct.unpack_from(">I", raw, 0x2C)[0]
            factory_name_id = struct.unpack_from(">h", raw, 0x30)[0]

            props_cnt, props_off = struct.unpack_from(">HI", raw, 0x3C)
            globs_cnt, globs_off = struct.unpack_from(">HI", raw, 0x42)
            hnd_cnt, hnd_off = struct.unpack_from(">HI", raw, 0x48)
            lit_cnt, lit_off = struct.unpack_from(">HI", raw, 0x4E)
            _, lit_data_off = struct.unpack_from(">II", raw, 0x54)

            prop_names = [names[struct.unpack_from(">H", raw, props_off + i * 2)[0]] for i in range(props_cnt)]
            glob_names = [names[struct.unpack_from(">H", raw, globs_off + i * 2)[0]] for i in range(globs_cnt)]

            literals: List[Tuple[str, object]] = []
            for i in range(lit_cnt):
                ltype, lval = struct.unpack_from(">II", raw, lit_off + i * 8)
                if ltype == 1:
                    slen = struct.unpack_from(">I", raw, lit_data_off + lval)[0]
                    raw_s = raw[lit_data_off + lval + 4 : lit_data_off + lval + 4 + max(0, slen - 1)]
                    literals.append(("str", raw_s.decode("latin1", errors="replace")))
                elif ltype == 4:
                    literals.append(("int", struct.unpack(">i", struct.pack(">I", lval))[0]))
                elif ltype == 9:
                    flen = struct.unpack_from(">I", raw, lit_data_off + lval)[0]
                    if flen == 8:
                        fval = struct.unpack_from(">d", raw, lit_data_off + lval + 4)[0]
                    elif flen == 10:
                        # 80-bit extended float (rare)
                        fval = 0.0
                    else:
                        fval = 0.0
                    literals.append(("float", fval))
                else:
                    literals.append((f"raw_{ltype}", lval))

            handlers: List[LingoHandler] = []
            pos = hnd_off
            for _ in range(hnd_cnt):
                (
                    name_id,
                    vec_pos,
                    clen,
                    coff,
                    argc,
                    argoff,
                    locc,
                    locoff,
                    glbc,
                    glboff,
                ) = struct.unpack_from(">HHIIHIHIHI", raw, pos)
                pos += 46
                hname = names[name_id] if 0 <= name_id < len(names) else f"handler_{name_id}"
                arg_names = [names[struct.unpack_from(">H", raw, argoff + i * 2)[0]] for i in range(argc)]
                local_names = [names[struct.unpack_from(">H", raw, locoff + i * 2)[0]] for i in range(locc)]
                hglob_names = [names[struct.unpack_from(">H", raw, glboff + i * 2)[0]] for i in range(glbc)]
                code = raw[coff : coff + clen]
                handlers.append(LingoHandler(hname, name_id, vec_pos, arg_names, local_names, hglob_names, code))

            cm = lscr_to_cast.get(rid) or cast_by_script_id.get(script_num + 1)
            cname = cm.name if cm else f"script_{rid}"
            cnum = cm.member_num if cm else 0
            fname = names[factory_name_id] if 0 <= factory_name_id < len(names) else ""

            scripts.append(
                LingoScript(
                    res_id=rid,
                    script_num=script_num,
                    script_flags=script_flags,
                    cast_id=cast_id,
                    factory_name=fname,
                    cast_name=cname,
                    cast_member_num=cnum,
                    property_names=prop_names,
                    global_names=glob_names,
                    literals=literals,
                    handlers=handlers,
                    names=names,
                )
            )
        return scripts


def load_game_containers(game_dir: str) -> List[Tuple[str, str, AfterburnerFile]]:
    """
    Loads the main movie (from main.dcr or Diner Dash.exe), gamelab_splash.dcr,
    and all active .cct cast libraries.
    Returns list of (logical_cast_name, rel_path, AfterburnerFile).
    """
    results: List[Tuple[str, str, AfterburnerFile]] = []

    main_dcr = os.path.join(game_dir, "main.dcr")
    exe_path = os.path.join(game_dir, "Diner Dash.exe")
    if os.path.exists(main_dcr):
        with open(main_dcr, "rb") as f:
            results.append(("Internal", "main.dcr", AfterburnerFile(f.read(), 0, "main.dcr")))
    elif os.path.exists(exe_path):
        with open(exe_path, "rb") as f:
            exe = f.read()
        results.append(("Internal", "main.dcr", AfterburnerFile(exe, MAIN_MOVIE_EXE_OFFSET, "Diner Dash.exe")))
    else:
        raise FileNotFoundError(f"Neither main.dcr nor Diner Dash.exe found in {game_dir}")

    splash_path = os.path.join(game_dir, "gamelab_splash.dcr")
    if os.path.exists(splash_path):
        with open(splash_path, "rb") as f:
            results.append(("gamelab_splash", "gamelab_splash.dcr", AfterburnerFile(f.read(), 0, "gamelab_splash.dcr")))

    # Canonical castLib name mapping from main movie's MCsL
    cast_map = {
        "config/config.cct": "config",
        "ext/anim.cct": "scripts.anim",
        "ext/conf.cct": "scripts.config",
        "ext/events.cct": "scripts.events",
        "ext/game.cct": "scripts.game",
        "ext/layout.cct": "scripts.layout",
        "ext/leveltext.cct": "leveltext",
        "ext/main.cct": "scripts.main",
        "ext/mode.cct": "scripts.mode",
        "ext/sprite.cct": "scripts.sprite",
        "ext/tutorial.cct": "scripts.tutorial",
        "ext/xml.cct": "scripts.xml",
        "gfx/doodles.cct": "doodles",
        "gfx/gfx.chez.cct": "gfx.chezflos",
        "gfx/gfx.diner.cct": "gfx.diner",
        "gfx/gfx.goddess.cct": "gfx.goddess",
        "gfx/gfx.intro.cct": "gfx.intro",
        "gfx/gfx.numbers.cct": "gfx.numbers",
        "gfx/gfx.people.blue.cct": "gfx.people.blue",
        "gfx/gfx.people.cct": "gfx.people",
        "gfx/gfx.people.green.cct": "gfx.people.green",
        "gfx/gfx.people.none.cct": "gfx.people.none",
        "gfx/gfx.people.orange.cct": "gfx.people.yellow",
        "gfx/gfx.people.purple.cct": "gfx.people.purple",
        "gfx/gfx.people.red.cct": "gfx.people.red",
        "gfx/gfx.room.cct": "gfx.room",
        "gfx/gfx.screens.cct": "gfx.screens",
        "gfx/gfx.seafood.cct": "gfx.finedining",
        "gfx/gfx.tiki.cct": "gfx.family",
        "snd/sfx.cct": "sfx",
    }

    for rel, cname in sorted(cast_map.items()):
        full = os.path.join(game_dir, rel)
        if os.path.exists(full):
            with open(full, "rb") as f:
                results.append((cname, rel, AfterburnerFile(f.read(), 0, rel)))

    return results
