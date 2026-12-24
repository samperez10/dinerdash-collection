#!/usr/bin/env python3
"""Extracts authentic 2004 Flo Android adaptive launcher icons & stages .dcr/.cct game assets."""

from __future__ import annotations

import argparse
import io
import math
import os
import shutil
import struct
import sys

from afterburner import AfterburnerFile, MAIN_MOVIE_EXE_OFFSET


def decode_packbits(src: bytes, expected: int) -> bytes:
    out = bytearray()
    i = 0
    n = len(src)
    while i < n and len(out) < expected:
        b = src[i]
        i += 1
        hdr = b - 256 if b >= 128 else b
        if hdr >= 0:
            cnt = hdr + 1
            out.extend(src[i : i + cnt])
            i += cnt
        elif hdr != -128:
            cnt = 1 - hdr
            val = src[i] if i < n else 0
            i += 1
            out.extend(bytes([val]) * cnt)
    if len(out) < expected:
        out.extend(b"\x00" * (expected - len(out)))
    return bytes(out[:expected])


def extract_flo_win_rgba(game_dir: str):
    """Extract the genuine 2004 GameLab flo_win + flo_win_mask (344x567 RGBA) from gfx.screens.cct."""
    from PIL import Image

    screens_path = os.path.join(game_dir, "gfx", "gfx.screens.cct")
    if not os.path.exists(screens_path):
        return None

    with open(screens_path, "rb") as f:
        af = AfterburnerFile(f.read(), 0, "gfx.screens.cct")

    order = af.parse_cast_order()  # CASt rid -> memberNum
    mnum_to_rid = {mnum: rid for rid, mnum in order.items()}
    by_owner: dict[int, list[tuple[int, str]]] = {}
    for rid, oid, tag in af.parse_key_table():
        by_owner.setdefault(oid, []).append((rid, tag))

    flo_cm = None
    mask_cm = None
    flo_rid = 0
    mask_rid = 0
    for rid, raw in af.by_tag("CASt"):
        cm = af.parse_cast_member(rid, raw, rid)
        if cm.cast_type == 1 and cm.name == "flo_win":
            flo_cm, flo_rid = cm, rid
        elif cm.cast_type == 1 and cm.name == "flo_win_mask":
            mask_cm, mask_rid = cm, rid

    if not flo_cm or not mask_cm or len(flo_cm.specific_raw) < 28:
        return None

    def find_child(owner_rid: int, tag_name: str) -> bytes | None:
        for crid, ctag in by_owner.get(owner_rid, []):
            if ctag == tag_name and crid in af.abmp:
                _, data = af.get_chunk(crid)
                return data
        return None

    bitd = find_child(flo_rid, "BITD")
    mask_bitd = find_child(mask_rid, "BITD")
    if not bitd or not mask_bitd:
        return None

    row_raw, t, l, b, r = struct.unpack_from(">Hhhhh", flo_cm.specific_raw, 0)
    w, h = r - l, b - t
    pitch = row_raw & 0x7FFF
    clut_id = struct.unpack_from(">h", flo_cm.specific_raw, 26)[0]

    # Load CLUT palette member from gfx.screens.cct (clut_id is 1-based memberNum; Director also stores 0-based in some casts)
    pal = [(255 - i, 255 - i, 255 - i) for i in range(256)]
    for cand_id in (clut_id, clut_id + 1):
        if cand_id > 0 and cand_id in mnum_to_rid:
            clut_raw = find_child(mnum_to_rid[cand_id], "CLUT")
            if clut_raw and len(clut_raw) >= 6:
                entries = min(256, len(clut_raw) // 6)
                for idx in range(entries):
                    rr, gg, bb = struct.unpack_from(">HHH", clut_raw, idx * 6)
                    pal[idx] = (rr >> 8, gg >> 8, bb >> 8)
                break

    m_row_raw, mt, ml, mb, mr = struct.unpack_from(">Hhhhh", mask_cm.specific_raw, 0)
    mw, mh = mr - ml, mb - mt
    mpitch = m_row_raw & 0x7FFF

    raw_px = bitd if len(bitd) == pitch * h else decode_packbits(bitd, pitch * h)
    raw_mk = mask_bitd if len(mask_bitd) == mpitch * mh else decode_packbits(mask_bitd, mpitch * mh)

    rgba = bytearray(w * h * 4)
    for y in range(h):
        prow = y * pitch
        mrow = y * mpitch
        drow = y * w * 4
        for x in range(w):
            cr, cg, cb = pal[raw_px[prow + x]]
            # Director Ink 9 grayscale mask: index 0=white(transparent), 255=black(opaque)
            a = raw_mk[mrow + x] if (x < mw and y < mh) else 255
            o = drow + x * 4
            rgba[o] = cr
            rgba[o + 1] = cg
            rgba[o + 2] = cb
            rgba[o + 3] = a

    return Image.frombytes("RGBA", (w, h), bytes(rgba))


def render_diner_backdrop(size: int):
    """Render a crisp retro diner coral-red radial gradient with subtle warm sunburst & checker sheen."""
    from PIL import Image, ImageDraw

    img = Image.new("RGBA", (size, size))
    px = img.load()
    cx = (size - 1) * 0.5
    cy = (size - 1) * 0.44
    max_r = size * 0.72
    tile = max(6.0, size / 11.5)

    for y in range(size):
        dy = y - cy
        for x in range(size):
            dx = x - cx
            dist = min(1.0, math.hypot(dx, dy) / max_r)
            t = dist * dist

            # Warm coral-cream center -> vibrant diner red -> rich burgundy rim
            if t < 0.35:
                u = t / 0.35
                r = int(248 + (222 - 248) * u)
                g = int(162 + (68 - 162) * u)
                b = int(112 + (74 - 112) * u)
            else:
                u = (t - 0.35) / 0.65
                r = int(222 + (148 - 222) * u)
                g = int(68 + (24 - 68) * u)
                b = int(74 + (38 - 74) * u)

            # Subtle diagonal diner diamond checker texture (kept gentle so Flo pops cleanly)
            u_rot = (dx + dy) / tile
            v_rot = (dx - dy) / tile
            if (int(math.floor(u_rot)) + int(math.floor(v_rot))) & 1:
                boost = int(12 * (1.0 - 0.45 * dist))
                r = min(255, r + boost)
                g = min(255, g + boost)
                b = min(255, b + boost)

            px[x, y] = (r, g, b, 255)

    return img


def build_flo_adaptive_icons(game_dir: str, res_dir: str, preview_path: str | None = None) -> bool:
    """Build crisp Android Adaptive Icons from the authentic 2004 GameLab flo_win artwork."""
    from PIL import Image, ImageChops, ImageDraw, ImageFilter

    flo_full = extract_flo_win_rgba(game_dir)
    if flo_full is None:
        return False

    # Crop Flo's iconic upper bust (spiky ponytail, green-eyed grin, blue apron & tip tray)
    # extending slightly past her waist so the lower edge bleeds cleanly beneath the circular/squircle mask.
    w, h = flo_full.size  # 344 x 567
    bust = flo_full.crop((0, 0, w, min(h, 395)))
    bbox = bust.getbbox()
    if bbox:
        bust = bust.crop((bbox[0], bbox[1], bbox[2], bust.height))

    # Render master 1024x1024 adaptive foreground (66% safe zone = 172..852px).
    # Scale Flo so her head, ponytail, and tray sit comfortably inside the safe circle while
    # her lower torso anchors cleanly to the bottom rim (no floating flat cutoff).
    master_sz = 1024
    fg_master = Image.new("RGBA", (master_sz, master_sz), (0, 0, 0, 0))

    target_w = 665
    scale = target_w / bust.width
    target_h = int(round(bust.height * scale))
    flo_scaled = bust.resize((target_w, target_h), Image.Resampling.LANCZOS)

    # Soft comic drop shadow behind Flo for crisp depth separation against the diner backdrop
    alpha = flo_scaled.getchannel("A")
    shadow = Image.new("RGBA", flo_scaled.size, (42, 6, 12, 0))
    shadow.putalpha(alpha.point(lambda a: int(a * 0.45)))
    shadow_canvas = Image.new("RGBA", (master_sz, master_sz), (0, 0, 0, 0))

    px_x = (master_sz - target_w) // 2 + 12
    px_y = 205
    shadow_canvas.paste(shadow, (px_x + 12, px_y + 16), shadow)
    shadow_canvas = shadow_canvas.filter(ImageFilter.GaussianBlur(radius=14))

    fg_master = Image.alpha_composite(fg_master, shadow_canvas)
    fg_master.paste(flo_scaled, (px_x, px_y), flo_scaled)

    # Composite master full-bleed icon (background + foreground) for legacy rounded-square & round icons
    bg_master = render_diner_backdrop(master_sz)
    full_master = Image.alpha_composite(bg_master, fg_master)

    # For legacy icons, zoom into the 72% inner adaptive window so Flo fills the icon at full size
    crop_pad = int(master_sz * 0.14)
    legacy_crop = full_master.crop((crop_pad, crop_pad, master_sz - crop_pad, master_sz - crop_pad))
    legacy_crop = legacy_crop.resize((512, 512), Image.Resampling.LANCZOS)

    # Rounded square mask (modern squircle-like 22% corner radius)
    sq_mask = Image.new("L", (512, 512), 0)
    ImageDraw.Draw(sq_mask).rounded_rectangle((16, 16, 496, 496), radius=108, fill=255)
    legacy_sq = Image.new("RGBA", (512, 512), (0, 0, 0, 0))
    legacy_sq.paste(legacy_crop, (0, 0), sq_mask)

    # Circle mask for ic_launcher_round
    rd_mask = Image.new("L", (512, 512), 0)
    ImageDraw.Draw(rd_mask).ellipse((16, 16, 496, 496), fill=255)
    legacy_rd = Image.new("RGBA", (512, 512), (0, 0, 0, 0))
    legacy_rd.paste(legacy_crop, (0, 0), rd_mask)

    if preview_path:
        os.makedirs(os.path.dirname(preview_path), exist_ok=True)
        legacy_rd.save(preview_path, "PNG")

    fg_densities = {
        "mipmap-mdpi": 108,
        "mipmap-hdpi": 162,
        "mipmap-xhdpi": 216,
        "mipmap-xxhdpi": 324,
        "mipmap-xxxhdpi": 432,
    }
    legacy_densities = {
        "mipmap-mdpi": 48,
        "mipmap-hdpi": 72,
        "mipmap-xhdpi": 96,
        "mipmap-xxhdpi": 144,
        "mipmap-xxxhdpi": 192,
    }
    for folder, px in fg_densities.items():
        out_dir = os.path.join(res_dir, folder)
        os.makedirs(out_dir, exist_ok=True)
        fg_master.resize((px, px), Image.Resampling.LANCZOS).save(
            os.path.join(out_dir, "ic_launcher_foreground.png"), "PNG"
        )
        lpx = legacy_densities[folder]
        legacy_sq.resize((lpx, lpx), Image.Resampling.LANCZOS).save(
            os.path.join(out_dir, "ic_launcher.png"), "PNG"
        )
        legacy_rd.resize((lpx, lpx), Image.Resampling.LANCZOS).save(
            os.path.join(out_dir, "ic_launcher_round.png"), "PNG"
        )

    print(f"Generated authentic 2004 Flo adaptive icons (native {bust.size[0]}x{bust.size[1]}) -> {res_dir}")
    return True


def extract_ico_from_pe(exe_path: str) -> bytes | None:
    try:
        import pefile
    except ImportError:
        return None

    pe = pefile.PE(exe_path, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
    if not hasattr(pe, "DIRECTORY_ENTRY_RESOURCE"):
        return None

    icons: dict[int, bytes] = {}
    group_data: bytes | None = None
    for res in pe.DIRECTORY_ENTRY_RESOURCE.entries:
        if res.id == 3:  # RT_ICON
            for entry in res.directory.entries:
                data_rva = entry.directory.entries[0].data.struct.OffsetToData
                size = entry.directory.entries[0].data.struct.Size
                icons[entry.id] = pe.get_memory_mapped_image()[data_rva : data_rva + size]
        elif res.id == 14 and group_data is None:  # RT_GROUP_ICON
            entry = res.directory.entries[0]
            data_rva = entry.directory.entries[0].data.struct.OffsetToData
            size = entry.directory.entries[0].data.struct.Size
            group_data = pe.get_memory_mapped_image()[data_rva : data_rva + size]

    if not group_data or not icons:
        return None

    reserved, rtype, count = struct.unpack_from("<HHH", group_data, 0)
    entries = []
    for i in range(count):
        off = 6 + i * 14
        w, h, cc, res0, planes, bpp, bytes_in_res, icon_id = struct.unpack_from("<BBBBHHIH", group_data, off)
        if icon_id in icons:
            entries.append((w, h, cc, res0, planes, bpp, icons[icon_id]))

    if not entries:
        return None

    buf = io.BytesIO()
    buf.write(struct.pack("<HHH", reserved, rtype, len(entries)))
    data_off = 6 + len(entries) * 16
    for w, h, cc, res0, planes, bpp, raw in entries:
        buf.write(struct.pack("<BBBBHHII", w, h, cc, res0, planes, bpp, len(raw), data_off))
        data_off += len(raw)
    for _, _, _, _, _, _, raw in entries:
        buf.write(raw)
    return buf.getvalue()


def generate_mipmaps(game_dir: str, res_dir: str, preview_path: str | None = None) -> None:
    try:
        from PIL import Image  # noqa: F401
    except ImportError:
        print("Warning: Pillow not installed; skipping launcher icon extraction", file=sys.stderr)
        return

    if build_flo_adaptive_icons(game_dir, res_dir, preview_path=preview_path):
        return

    exe_path = os.path.join(game_dir, "Diner Dash.exe")
    ico_bytes = extract_ico_from_pe(exe_path)
    if not ico_bytes:
        print("Warning: Could not extract PE icon from Diner Dash.exe", file=sys.stderr)
        return

    from PIL import Image

    img = Image.open(io.BytesIO(ico_bytes))
    best = img.convert("RGBA")
    if hasattr(img, "ico") and hasattr(img.ico, "sizes"):
        sizes = sorted(img.ico.sizes(), key=lambda s: (s[0] * s[1]), reverse=True)
        if sizes:
            img.size = sizes[0]
            best = img.convert("RGBA")

    densities = {
        "mipmap-mdpi": 48,
        "mipmap-hdpi": 72,
        "mipmap-xhdpi": 96,
        "mipmap-xxhdpi": 144,
        "mipmap-xxxhdpi": 192,
    }
    for folder, px in densities.items():
        out_dir = os.path.join(res_dir, folder)
        os.makedirs(out_dir, exist_ok=True)
        best.resize((px, px), Image.Resampling.LANCZOS).save(os.path.join(out_dir, "ic_launcher.png"), "PNG")
    print(f"Extracted fallback PE launcher icons ({best.size[0]}x{best.size[1]}) -> {res_dir}")


def stage_game_assets(game_dir: str, assets_out: str) -> None:
    os.makedirs(assets_out, exist_ok=True)
    exe_path = os.path.join(game_dir, "Diner Dash.exe")
    exe_data = open(exe_path, "rb").read()
    af = AfterburnerFile(exe_data, MAIN_MOVIE_EXE_OFFSET, "Diner Dash.exe")
    main_dcr_out = os.path.join(assets_out, "main.dcr")
    with open(main_dcr_out, "wb") as f:
        f.write(af.raw_container_bytes())

    splash_src = os.path.join(game_dir, "gamelab_splash.dcr")
    if os.path.exists(splash_src):
        shutil.copy2(splash_src, os.path.join(assets_out, "gamelab_splash.dcr"))

    skipped = {"conf_CHEAT.cct", "conf_NOCHEAT.cct"}
    copied = 2
    total_bytes = os.path.getsize(main_dcr_out) + (os.path.getsize(splash_src) if os.path.exists(splash_src) else 0)
    for sub in ("config", "ext", "gfx", "snd"):
        src_sub = os.path.join(game_dir, sub)
        dst_sub = os.path.join(assets_out, sub)
        os.makedirs(dst_sub, exist_ok=True)
        for fn in sorted(os.listdir(src_sub)):
            if not fn.endswith(".cct") or fn in skipped:
                continue
            sp = os.path.join(src_sub, fn)
            dp = os.path.join(dst_sub, fn)
            shutil.copy2(sp, dp)
            copied += 1
            total_bytes += os.path.getsize(dp)

    print(f"Staged {copied} Director asset files ({total_bytes / (1024*1024):.2f} MB) -> {assets_out}")


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract icons & stage Diner Dash Director assets")
    ap.add_argument("game_dir", help="Path to Diner Dash retail game directory")
    ap.add_argument("--res-out", help="Android res directory for mipmap icons")
    ap.add_argument("--assets-out", help="Output directory for staged .dcr/.cct assets")
    ap.add_argument("--icon-preview", help="Optional output PNG path for round icon visual preview")
    args = ap.parse_args()

    if args.res_out:
        generate_mipmaps(args.game_dir, args.res_out, preview_path=args.icon_preview)
    if args.assets_out:
        stage_game_assets(args.game_dir, args.assets_out)


if __name__ == "__main__":
    main()
