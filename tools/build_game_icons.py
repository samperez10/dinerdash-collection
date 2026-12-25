#!/usr/bin/env python3
"""Build authentic 512x512 game identity icons from retail DD1, DD2, DD3 & DD4 assets into inputs/res."""

from __future__ import annotations

import io
import math
import struct
import sys
from collections import deque
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "games" / "dd1" / "tools"))
from extract_assets import extract_flo_win_rgba, render_diner_backdrop  # noqa: E402


def render_diamond_backdrop(size: int, c0: tuple[int, int, int], c1: tuple[int, int, int],
                            c2: tuple[int, int, int]) -> Image.Image:
    img = Image.new("RGBA", (size, size))
    px = img.load()
    cx = (size - 1) * 0.5
    cy = (size - 1) * 0.44
    max_r = size * 0.72
    tile = max(6.0, size / 10.0)
    for y in range(size):
        dy = y - cy
        for x in range(size):
            dx = x - cx
            dist = min(1.0, math.hypot(dx, dy) / max_r)
            t = dist * dist
            if t < 0.38:
                u = t / 0.38
                r = int(c0[0] + (c1[0] - c0[0]) * u)
                g = int(c0[1] + (c1[1] - c0[1]) * u)
                b = int(c0[2] + (c1[2] - c0[2]) * u)
            else:
                u = (t - 0.38) / 0.62
                r = int(c1[0] + (c2[0] - c1[0]) * u)
                g = int(c1[1] + (c2[1] - c1[1]) * u)
                b = int(c1[2] + (c2[2] - c1[2]) * u)
            u_rot = (dx + dy) / tile
            v_rot = (dx - dy) / tile
            if (int(math.floor(u_rot)) + int(math.floor(v_rot))) & 1:
                boost = int(13 * (1.0 - 0.45 * dist))
                r = min(255, r + boost)
                g = min(255, g + boost)
                b = min(255, b + boost)
            px[x, y] = (r, g, b, 255)
    return img


def compose_flo_tile(flo_full: Image.Image, backdrop: Image.Image, crop_y_frac: float,
                     target_w_frac: float, offset_x: int, top_y: int,
                     shadow_rgb: tuple[int, int, int]) -> Image.Image:
    sz = backdrop.width
    w, h = flo_full.size
    bust = flo_full.crop((0, 0, w, min(h, int(h * crop_y_frac))))
    bbox = bust.getbbox()
    if bbox:
        bust = bust.crop((bbox[0], bbox[1], bbox[2], bust.height))
    tw = int(sz * target_w_frac)
    th = int(round(bust.height * (tw / bust.width)))
    flo = bust.resize((tw, th), Image.Resampling.LANCZOS)

    alpha = flo.getchannel("A")
    shadow = Image.new("RGBA", flo.size, (*shadow_rgb, 0))
    shadow.putalpha(alpha.point(lambda a: int(a * 0.45)))
    sc = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    px_x = (sz - tw) // 2 + offset_x
    px_y = top_y
    sc.paste(shadow, (px_x + 8, px_y + 10), shadow)
    sc = sc.filter(ImageFilter.GaussianBlur(radius=9))

    out = Image.alpha_composite(backdrop, sc)
    out.paste(flo, (px_x, px_y), flo)
    return out


def extract_dd2_numeral(logo_path: Path) -> Image.Image:
    logo = Image.open(logo_path).convert("RGBA")
    lw, lh = logo.size
    lpx = logo.load()
    vis = [[False] * lw for _ in range(lh)]
    seed = None
    for sx in range(lw - 20, lw - 80, -2):
        for sy in range(20, 60, 2):
            if lpx[sx, sy][3] > 200:
                seed = (sx, sy)
                break
        if seed:
            break
    if seed is None:
        raise RuntimeError(f"Could not locate DD2 numeral '2' in {logo_path}")

    q = deque([seed])
    vis[seed[1]][seed[0]] = True
    minx = maxx = seed[0]
    miny = maxy = seed[1]
    while q:
        cx, cy = q.popleft()
        if cx < minx:
            minx = cx
        if cx > maxx:
            maxx = cx
        if cy < miny:
            miny = cy
        if cy > maxy:
            maxy = cy
        for nx, ny in (
            (cx - 1, cy), (cx + 1, cy), (cx, cy - 1), (cx, cy + 1),
            (cx - 1, cy - 1), (cx + 1, cy - 1), (cx - 1, cy + 1), (cx + 1, cy + 1),
        ):
            if 0 <= nx < lw and 0 <= ny < lh and not vis[ny][nx] and lpx[nx, ny][3] > 8:
                vis[ny][nx] = True
                q.append((nx, ny))

    num2 = Image.new("RGBA", (maxx - minx + 1, maxy - miny + 1), (0, 0, 0, 0))
    npx = num2.load()
    for y in range(miny, maxy + 1):
        for x in range(minx, maxx + 1):
            if vis[y][x]:
                npx[x - minx, y - miny] = lpx[x, y]
    return num2


def _cubic_bezier(p0: tuple[float, float], p1: tuple[float, float],
                  p2: tuple[float, float], p3: tuple[float, float],
                  steps: int = 24) -> list[tuple[float, float]]:
    pts: list[tuple[float, float]] = []
    for i in range(steps + 1):
        t = i / steps
        mt = 1.0 - t
        x = (mt**3) * p0[0] + 3 * (mt**2) * t * p1[0] + 3 * mt * (t**2) * p2[0] + (t**3) * p3[0]
        y = (mt**3) * p0[1] + 3 * (mt**2) * t * p1[1] + 3 * mt * (t**2) * p2[1] + (t**3) * p3[1]
        pts.append((x, y))
    return pts


def render_dd3_numeral() -> Image.Image:
    """Render a deterministic, 4x-supersampled comic '3' matching DD2's authentic orange '2'."""
    S = 4
    w, h = 240 * S, 260 * S

    def sc(x: float, y: float) -> tuple[float, float]:
        return (x * S, y * S)

    # Outer contour of a bold, chunky PlayFirst-style '3' in 240x260 design space
    poly: list[tuple[float, float]] = []
    poly.append(sc(46, 72))
    # Top arch sweeping clockwise to upper-right bulge
    poly += _cubic_bezier(sc(46, 72), sc(56, 26), sc(184, 20), sc(194, 78))
    # Upper-right curve into center waist notch
    poly += _cubic_bezier(sc(194, 78), sc(198, 108), sc(174, 124), sc(146, 128))
    # Lower-right bigger belly sweeping down to bottom
    poly += _cubic_bezier(sc(146, 128), sc(188, 134), sc(208, 162), sc(196, 198))
    # Bottom sweep left to lower-left terminal
    poly += _cubic_bezier(sc(196, 198), sc(180, 238), sc(68, 240), sc(40, 192))
    # Lower-left flat comic bevel inward
    poly.append(sc(86, 174))
    # Inner bottom-bowl curve back right
    poly += _cubic_bezier(sc(86, 174), sc(98, 196), sc(146, 196), sc(148, 172))
    # Inner bottom-bowl up to inner waist bar
    poly += _cubic_bezier(sc(148, 172), sc(149, 150), sc(126, 144), sc(96, 145))
    poly.append(sc(96, 112))
    # Inner top-bowl curve right and up
    poly += _cubic_bezier(sc(96, 112), sc(126, 113), sc(145, 104), sc(144, 86))
    # Inner top-bowl back to upper-left bevel
    poly += _cubic_bezier(sc(144, 86), sc(143, 66), sc(100, 65), sc(90, 86))
    poly.append(sc(46, 72))

    # Build crisp fill mask + dilated outline mask + subtle 3D comic extrude
    fill_mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(fill_mask).polygon(poly, fill=255)

    outline_r = 9 * S
    outline_mask = fill_mask.filter(ImageFilter.MaxFilter(outline_r * 2 + 1))

    # 3D black-chocolate drop extrude shifted slightly down-right
    extrude_mask = Image.new("L", (w, h), 0)
    extrude_mask.paste(outline_mask, (5 * S, 7 * S))

    # Vertical sunset-cream -> bright amber -> deep tangerine gradient matching DD2's '2'
    grad = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gpx = grad.load()
    y_top, y_bot = 36 * S, 224 * S
    for y in range(h):
        t = max(0.0, min(1.0, (y - y_top) / float(y_bot - y_top)))
        if t < 0.45:
            u = t / 0.45
            r = int(255 + (255 - 255) * u)
            g = int(244 + (196 - 244) * u)
            b = int(176 + (82 - 176) * u)
        else:
            u = (t - 0.45) / 0.55
            r = int(255 + (236 - 255) * u)
            g = int(196 + (122 - 196) * u)
            b = int(82 + (24 - 82) * u)
        row_col = (r, g, b, 255)
        for x in range(w):
            gpx[x, y] = row_col

    canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ext_col = Image.new("RGBA", (w, h), (28, 16, 10, 255))
    ink_col = Image.new("RGBA", (w, h), (22, 14, 10, 255))
    canvas.paste(ext_col, (0, 0), extrude_mask)
    canvas.paste(ink_col, (0, 0), outline_mask)
    canvas.paste(grad, (0, 0), fill_mask)

    # Slight playful counter-clockwise tilt matching DD2's jaunty numeral
    canvas = canvas.rotate(4.0, resample=Image.Resampling.BICUBIC, expand=True)
    down = canvas.resize((canvas.width // S, canvas.height // S), Image.Resampling.LANCZOS)
    bbox = down.getbbox()
    return down.crop(bbox) if bbox else down


def render_dd4_numeral() -> Image.Image:
    """Render a deterministic, 4x-supersampled comic '4' matching DD2/DD3's PlayFirst badge."""
    S = 4
    w, h = 240 * S, 260 * S

    def sc(x: float, y: float) -> tuple[float, float]:
        return (x * S, y * S)

    # Bold, chunky closed-counter PlayFirst-style '4'
    outer = [
        sc(132, 32), sc(184, 32), sc(184, 146), sc(212, 146),
        sc(212, 188), sc(184, 188), sc(184, 228), sc(134, 228),
        sc(134, 188), sc(30, 188), sc(30, 144),
    ]
    hole = [
        sc(134, 84), sc(84, 146), sc(134, 146),
    ]

    fill_mask = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(fill_mask)
    d.polygon(outer, fill=255)
    d.polygon(hole, fill=0)

    outline_r = 9 * S
    outline_mask = fill_mask.filter(ImageFilter.MaxFilter(outline_r * 2 + 1))

    extrude_mask = Image.new("L", (w, h), 0)
    extrude_mask.paste(outline_mask, (5 * S, 7 * S))

    grad = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gpx = grad.load()
    y_top, y_bot = 32 * S, 228 * S
    for y in range(h):
        t = max(0.0, min(1.0, (y - y_top) / float(y_bot - y_top)))
        if t < 0.45:
            u = t / 0.45
            r = 255
            g = int(244 + (196 - 244) * u)
            b = int(176 + (82 - 176) * u)
        else:
            u = (t - 0.45) / 0.55
            r = int(255 + (236 - 255) * u)
            g = int(196 + (122 - 196) * u)
            b = int(82 + (24 - 82) * u)
        row_col = (r, g, b, 255)
        for x in range(w):
            gpx[x, y] = row_col

    canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ext_col = Image.new("RGBA", (w, h), (28, 16, 10, 255))
    ink_col = Image.new("RGBA", (w, h), (22, 14, 10, 255))
    canvas.paste(ext_col, (0, 0), extrude_mask)
    canvas.paste(ink_col, (0, 0), outline_mask)
    canvas.paste(grad, (0, 0), fill_mask)

    canvas = canvas.rotate(4.0, resample=Image.Resampling.BICUBIC, expand=True)
    down = canvas.resize((canvas.width // S, canvas.height // S), Image.Resampling.LANCZOS)
    bbox = down.getbbox()
    return down.crop(bbox) if bbox else down


def compose_dd4_tile(mainmenu_path: Path) -> Image.Image:
    """Compose DD4 icon from authentic twilight fireworks + Flo & Grandma in the pink convertible."""
    src = Image.open(mainmenu_path).convert("RGBA")
    # Crop a 460x460 square framing twilight fireworks above and Flo + Grandma + pink convertible below
    crop = src.crop((95, 78, 555, 538)).resize((512, 512), Image.Resampling.LANCZOS)
    # Subtle warm vignette toward edges so the bright pink car & '4' badge pop at launcher sizes
    vig = Image.new("RGBA", (512, 512), (0, 0, 0, 0))
    vpx = vig.load()
    for y in range(512):
        dy = (y - 246.0) / 256.0
        for x in range(512):
            dx = (x - 256.0) / 256.0
            d = math.hypot(dx, dy)
            if d > 0.72:
                a = int(min(96.0, ((d - 0.72) / 0.70) ** 1.6 * 120.0))
                vpx[x, y] = (18, 10, 38, a)
    tile = Image.alpha_composite(crop, vig)
    num4 = render_dd4_numeral()
    return paste_badge(tile, num4, target_h=182, shadow_rgb=(18, 8, 36))


def extract_pfpk_image(pfp_path: Path, member_name: str) -> Image.Image:
    """Read a named image entry directly from a PlayFirst PFPK archive."""
    data = pfp_path.read_bytes()
    if len(data) < 8 or data[:4] != b"PFPK":
        raise RuntimeError(f"Not a PFPK archive: {pfp_path}")
    count = struct.unpack_from("<I", data, 4)[0]
    off = 8
    target = member_name.lower()
    for _ in range(count):
        nlen = data[off]
        off += 1
        name = data[off:off + nlen].decode("latin1")
        off += nlen
        foff, sz = struct.unpack_from("<II", data, off)
        off += 8
        if name.lower() == target:
            return Image.open(io.BytesIO(data[foff:foff + sz])).convert("RGBA")
    raise RuntimeError(f"Entry {member_name!r} not found in {pfp_path}")


def render_dd5_numeral() -> Image.Image:
    """Render a deterministic, 4x-supersampled comic '5' matching DD2/DD3/DD4's PlayFirst badge."""
    S = 4
    w, h = 240 * S, 260 * S

    def sc(x: float, y: float) -> tuple[float, float]:
        return (x * S, y * S)

    poly: list[tuple[float, float]] = []
    # Top bar left -> right
    poly.append(sc(58, 34))
    poly.append(sc(190, 34))
    poly.append(sc(184, 76))
    poly.append(sc(102, 76))
    # Down short stem to waist
    poly.append(sc(96, 108))
    # Outer belly sweeping right & down
    poly += _cubic_bezier(sc(96, 108), sc(158, 96), sc(206, 126), sc(198, 174))
    # Bottom bowl sweeping left
    poly += _cubic_bezier(sc(198, 174), sc(190, 232), sc(74, 240), sc(42, 194))
    # Lower-left comic bevel
    poly.append(sc(86, 170))
    # Inner bottom-bowl curve back right & up
    poly += _cubic_bezier(sc(86, 170), sc(102, 196), sc(146, 194), sc(148, 168))
    poly += _cubic_bezier(sc(148, 168), sc(150, 142), sc(114, 134), sc(84, 146))
    # Up outer left stem back to top-left corner
    poly.append(sc(48, 138))
    poly.append(sc(58, 34))

    fill_mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(fill_mask).polygon(poly, fill=255)

    outline_r = 9 * S
    outline_mask = fill_mask.filter(ImageFilter.MaxFilter(outline_r * 2 + 1))

    extrude_mask = Image.new("L", (w, h), 0)
    extrude_mask.paste(outline_mask, (5 * S, 7 * S))

    grad = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gpx = grad.load()
    y_top, y_bot = 34 * S, 228 * S
    for y in range(h):
        t = max(0.0, min(1.0, (y - y_top) / float(y_bot - y_top)))
        if t < 0.45:
            u = t / 0.45
            r = 255
            g = int(244 + (196 - 244) * u)
            b = int(176 + (82 - 176) * u)
        else:
            u = (t - 0.45) / 0.55
            r = int(255 + (236 - 255) * u)
            g = int(196 + (122 - 196) * u)
            b = int(82 + (24 - 82) * u)
        row_col = (r, g, b, 255)
        for x in range(w):
            gpx[x, y] = row_col

    canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ext_col = Image.new("RGBA", (w, h), (28, 16, 10, 255))
    ink_col = Image.new("RGBA", (w, h), (22, 14, 10, 255))
    canvas.paste(ext_col, (0, 0), extrude_mask)
    canvas.paste(ink_col, (0, 0), outline_mask)
    canvas.paste(grad, (0, 0), fill_mask)

    canvas = canvas.rotate(4.0, resample=Image.Resampling.BICUBIC, expand=True)
    down = canvas.resize((canvas.width // S, canvas.height // S), Image.Resampling.LANCZOS)
    bbox = down.getbbox()
    return down.crop(bbox) if bbox else down


def compose_dd5_tile(pfp_path: Path) -> Image.Image:
    """Compose DD5 icon from authentic BOOM! explosion backdrop + Flo charging with burger tray."""
    bg_src = extract_pfpk_image(pfp_path, "mainmenu/background_explosion.jpg")
    # Crop centered square showing the dramatic comic explosion cloud & purple sunburst rays
    bw, bh = bg_src.size
    side = min(bw, bh)
    x0 = (bw - side) // 2
    y0 = max(0, (bh - side) // 2 - 20)
    bg = bg_src.crop((x0, y0, x0 + side, y0 + side)).resize((512, 512), Image.Resampling.LANCZOS)

    flo_src = extract_pfpk_image(pfp_path, "mainmenu/flo.png")
    tile = compose_flo_tile(flo_src, bg, crop_y_frac=0.80, target_w_frac=0.94,
                            offset_x=-10, top_y=18, shadow_rgb=(36, 10, 48))
    num5 = render_dd5_numeral()
    return paste_badge(tile, num5, target_h=182, shadow_rgb=(28, 10, 44))


def compose_dd6_tile(pfp_path: Path) -> Image.Image:
    """Compose authentic Diner Dash: Flo Through Time icon (time-vortex Flo with tray & sword, no '6')."""
    src = extract_pfpk_image(pfp_path, "menu/mainmenu.jpg")
    # Frame Flo flying across the emerald time vortex holding her silver cloche tray & sword,
    # with pirate ship, castle, pyramids, flying car, and Grandma in view.
    crop = src.crop((290, 8, 750, 468)).resize((512, 512), Image.Resampling.LANCZOS)
    vig = Image.new("RGBA", (512, 512), (0, 0, 0, 0))
    vpx = vig.load()
    for y in range(512):
        dy = (y - 246.0) / 256.0
        for x in range(512):
            dx = (x - 256.0) / 256.0
            d = math.hypot(dx, dy)
            if d > 0.74:
                a = int(min(92.0, ((d - 0.74) / 0.68) ** 1.6 * 115.0))
                vpx[x, y] = (8, 28, 24, a)
    return Image.alpha_composite(crop, vig)


def _smooth_outline(alpha: Image.Image, radius: float) -> Image.Image:
    b = alpha.filter(ImageFilter.GaussianBlur(radius=radius))
    return b.point(lambda a: 0 if a < 28 else (255 if a > 92 else int((a - 28) * 255 / 64)))


def render_collection_starburst_bg(size: int) -> Image.Image:
    """Ruby-red diner diamond-checkered radial starburst for the Collection launcher icon."""
    img = Image.new("RGBA", (size, size))
    px = img.load()
    cx, cy = (size - 1) * 0.5, (size - 1) * 0.46
    max_r = size * 0.65
    tile = max(8.0, size / 11.0)
    for y in range(size):
        dy = y - cy
        for x in range(size):
            dx = x - cx
            dist = min(1.0, math.hypot(dx, dy) / max_r)
            ang = math.atan2(dy, dx)
            t = dist ** 1.15
            if t < 0.40:
                u = t / 0.40
                r = int(255 + (224 - 255) * u)
                g = int(202 + (44 - 202) * u)
                b = int(84 + (50 - 84) * u)
            else:
                u = (t - 0.40) / 0.60
                r = int(224 + (118 - 224) * u)
                g = int(44 + (12 - 44) * u)
                b = int(50 + (24 - 50) * u)
            ray = 0.5 + 0.5 * math.cos(ang * 12.0)
            ray_boost = int(18 * ray * (1.0 - 0.30 * dist))
            u_rot = (dx + dy) / tile
            v_rot = (dx - dy) / tile
            chk = int(10 * (1.0 - 0.38 * dist)) if ((int(math.floor(u_rot)) + int(math.floor(v_rot))) & 1) else 0
            px[x, y] = (
                min(255, r + ray_boost + chk),
                min(255, g + int(ray_boost * 0.55) + chk),
                min(255, b + int(ray_boost * 0.25) + chk),
                255,
            )
    return img


def build_collection_launcher_icons(flo_src: Image.Image, res_out: Path) -> None:
    """Build Android adaptive + legacy mipmaps starring authentic PlayFirst Flo."""
    sz = 512
    bg = render_collection_starburst_bg(sz)

    w, h = flo_src.size
    bust = flo_src.crop((0, 0, w, int(h * 0.63)))
    bb = bust.getbbox()
    if bb:
        bust = bust.crop((bb[0], bb[1], bb[2], bust.height))
    tw = int(sz * 0.62)
    th = int(round(bust.height * (tw / bust.width)))
    flo = bust.resize((tw, th), Image.Resampling.LANCZOS)

    pad = 24
    padded = Image.new("RGBA", (tw + pad * 2, th + pad * 2), (0, 0, 0, 0))
    padded.paste(flo, (pad, pad), flo)
    a = padded.getchannel("A")
    rim_a = _smooth_outline(a, 5.5)
    rim = Image.new("RGBA", padded.size, (255, 248, 224, 0))
    rim.putalpha(rim_a)
    sh = Image.new("RGBA", padded.size, (58, 6, 16, 0))
    sh.putalpha(rim_a.point(lambda v: int(v * 0.55)))

    px_x = (sz - padded.width) // 2 - 4
    px_y = 84

    medallion = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    md = ImageDraw.Draw(medallion)
    cx, cy = sz // 2, sz // 2
    md.ellipse((cx - 158, cy - 158, cx + 158, cy + 158), outline=(255, 232, 164, 155), width=6)
    md.ellipse((cx - 148, cy - 148, cx + 148, cy + 148), outline=(255, 250, 232, 90), width=2)

    fg = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    fg = Image.alpha_composite(fg, medallion)
    sh_c = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    sh_c.paste(sh, (px_x + 5, px_y + 9), sh)
    sh_c = sh_c.filter(ImageFilter.GaussianBlur(radius=8))
    fg = Image.alpha_composite(fg, sh_c)
    fg.paste(rim, (px_x, px_y), rim)
    fg.paste(padded, (px_x, px_y), padded)

    full = Image.alpha_composite(bg, fg)
    # Crop inner 66.7% safe zone for legacy launcher icons (square rounded + round)
    s0 = int(round(sz * (1.0 / 6.0)))
    s1 = sz - s0
    legacy_src = full.crop((s0, s0, s1, s1))

    densities = [
        ("mipmap-mdpi", 108, 48),
        ("mipmap-hdpi", 162, 72),
        ("mipmap-xhdpi", 216, 96),
        ("mipmap-xxhdpi", 324, 144),
        ("mipmap-xxxhdpi", 432, 192),
    ]
    for folder, adapt_sz, leg_sz in densities:
        mdir = res_out / folder
        mdir.mkdir(parents=True, exist_ok=True)
        bg.resize((adapt_sz, adapt_sz), Image.Resampling.LANCZOS).convert("RGB").save(
            mdir / "ic_collection_bg.png", "PNG", optimize=True
        )
        fg.resize((adapt_sz, adapt_sz), Image.Resampling.LANCZOS).save(
            mdir / "ic_collection_fg.png", "PNG", optimize=True
        )
        # Legacy rounded-square icon
        sq = legacy_src.resize((leg_sz, leg_sz), Image.Resampling.LANCZOS)
        sq_mask = Image.new("L", (leg_sz, leg_sz), 0)
        ImageDraw.Draw(sq_mask).rounded_rectangle(
            (0, 0, leg_sz - 1, leg_sz - 1), radius=max(6, leg_sz // 5), fill=255
        )
        sq_out = Image.new("RGBA", (leg_sz, leg_sz), (0, 0, 0, 0))
        sq_out.paste(sq, (0, 0), sq_mask)
        sq_out.save(mdir / "ic_collection_launcher.png", "PNG", optimize=True)
        # Legacy round icon
        rd_mask = Image.new("L", (leg_sz, leg_sz), 0)
        ImageDraw.Draw(rd_mask).ellipse((0, 0, leg_sz - 1, leg_sz - 1), fill=255)
        rd_out = Image.new("RGBA", (leg_sz, leg_sz), (0, 0, 0, 0))
        rd_out.paste(sq, (0, 0), rd_mask)
        rd_out.save(mdir / "ic_collection_launcher_round.png", "PNG", optimize=True)


def paste_badge(tile: Image.Image, badge: Image.Image, target_h: int,
                shadow_rgb: tuple[int, int, int]) -> Image.Image:
    bw = int(round(badge.width * (target_h / badge.height)))
    bs = badge.resize((bw, target_h), Image.Resampling.LANCZOS)
    nx = tile.width - bw - 22
    ny = tile.height - target_h - 18
    alpha = bs.getchannel("A")
    sh = Image.new("RGBA", bs.size, (*shadow_rgb, 0))
    sh.putalpha(alpha.point(lambda a: int(a * 0.55)))
    sc = Image.new("RGBA", tile.size, (0, 0, 0, 0))
    sc.paste(sh, (nx + 5, ny + 7), sh)
    sc = sc.filter(ImageFilter.GaussianBlur(radius=6))
    out = Image.alpha_composite(tile, sc)
    out.paste(bs, (nx, ny), bs)
    return out


def main() -> int:
    if len(sys.argv) not in (4, 5, 6, 7, 8):
        print(
            f"Usage: {sys.argv[0]} <dd1_game_dir> <dd2_assets_dir> [dd3_assets_dir] [dd4_assets_dir] [dd5_assets_dir] [dd6_assets_dir] <res_out_dir>",
            file=sys.stderr,
        )
        return 2

    dd1_game = sys.argv[1]
    dd2_assets = Path(sys.argv[2])
    dd3_assets = Path(sys.argv[3]) if len(sys.argv) >= 5 else None
    dd4_assets = Path(sys.argv[4]) if len(sys.argv) >= 6 else None
    dd5_assets = Path(sys.argv[5]) if len(sys.argv) >= 7 else None
    dd6_assets = Path(sys.argv[6]) if len(sys.argv) == 8 else None
    res_out = Path(sys.argv[-1])
    nodpi = res_out / "drawable-nodpi"
    nodpi.mkdir(parents=True, exist_ok=True)

    # DD1: authentic 2004 GameLab flo_win on coral-red diner diamond backdrop
    flo1 = extract_flo_win_rgba(dd1_game)
    if flo1 is None:
        raise RuntimeError(f"Failed to extract flo_win from {dd1_game}")
    bg1 = render_diner_backdrop(512)
    tile1 = compose_flo_tile(flo1, bg1, crop_y_frac=0.64, target_w_frac=0.90,
                             offset_x=10, top_y=30, shadow_rgb=(42, 6, 12))
    tile1.convert("RGB").save(nodpi / "ic_game_dd1.png", "PNG", optimize=True)

    # DD2: authentic 2006 PlayFirst flo_win + authentic orange '2' on DinerTown cobalt-amber backdrop
    flo2 = Image.open(dd2_assets / "backgrounds" / "flo_win.png").convert("RGBA")
    bg2 = render_diamond_backdrop(512, (255, 196, 86), (44, 120, 198), (18, 48, 108))
    tile2 = compose_flo_tile(flo2, bg2, crop_y_frac=0.68, target_w_frac=0.82,
                             offset_x=-14, top_y=28, shadow_rgb=(12, 22, 54))
    num2 = extract_dd2_numeral(dd2_assets / "backgrounds" / "mainmenu_logo.png")
    tile2 = paste_badge(tile2, num2, target_h=185, shadow_rgb=(10, 18, 42))
    tile2.convert("RGB").save(nodpi / "ic_game_dd2.png", "PNG", optimize=True)

    # DD3: authentic 2006 Flo on the Go vacation Flo (comics/flo.png) on Caribbean teal & sunset gold
    if dd3_assets is not None:
        flo3 = Image.open(dd3_assets / "comics" / "flo.png").convert("RGBA")
        bg3 = render_diamond_backdrop(512, (255, 222, 118), (20, 158, 174), (10, 68, 92))
        tile3 = compose_flo_tile(flo3, bg3, crop_y_frac=1.0, target_w_frac=0.92,
                                 offset_x=-6, top_y=36, shadow_rgb=(8, 34, 48))
        num3 = render_dd3_numeral()
        tile3 = paste_badge(tile3, num3, target_h=182, shadow_rgb=(8, 28, 40))
        tile3.convert("RGB").save(nodpi / "ic_game_dd3.png", "PNG", optimize=True)

    # DD4: authentic 2007 Hometown Hero twilight fireworks + Flo & Grandma in the pink convertible
    if dd4_assets is not None:
        tile4 = compose_dd4_tile(dd4_assets / "menu" / "mainmenu.jpg")
        tile4.convert("RGB").save(nodpi / "ic_game_dd4.png", "PNG", optimize=True)

    # DD5: authentic 2010 BOOM! comic explosion + Flo charging with tray
    if dd5_assets is not None:
        tile5 = compose_dd5_tile(dd5_assets / "assets.pfp")
        tile5.convert("RGB").save(nodpi / "ic_game_dd5.png", "PNG", optimize=True)

    # Flo Through Time: authentic 2008 emerald time-vortex Flo with tray & sword (no fake '6')
    if dd6_assets is not None:
        tile6 = compose_dd6_tile(dd6_assets / "assets.pfp")
        tile6.convert("RGB").save(nodpi / "ic_game_dd6.png", "PNG", optimize=True)

    # Collection app icon: authentic PlayFirst Flo on ruby-red diner diamond starburst
    build_collection_launcher_icons(flo2, res_out)

    print(f"Generated authentic port + collection icons in {res_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
