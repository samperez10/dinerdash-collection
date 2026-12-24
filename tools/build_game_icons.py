#!/usr/bin/env python3
"""Build authentic 512x512 game identity icons from retail DD1 & DD2 assets into inputs/res."""

from __future__ import annotations

import math
import sys
from collections import deque
from pathlib import Path

from PIL import Image, ImageFilter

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


def main() -> int:
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <dd1_game_dir> <dd2_assets_dir> <res_out_dir>", file=sys.stderr)
        return 2

    dd1_game = sys.argv[1]
    dd2_assets = Path(sys.argv[2])
    nodpi = Path(sys.argv[3]) / "drawable-nodpi"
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
    n_h = 185
    n_w = int(round(num2.width * (n_h / num2.height)))
    num2_s = num2.resize((n_w, n_h), Image.Resampling.LANCZOS)
    nx = 512 - n_w - 20
    ny = 512 - n_h - 16
    n_alpha = num2_s.getchannel("A")
    n_sh = Image.new("RGBA", num2_s.size, (10, 18, 42, 0))
    n_sh.putalpha(n_alpha.point(lambda a: int(a * 0.55)))
    n_sc = Image.new("RGBA", (512, 512), (0, 0, 0, 0))
    n_sc.paste(n_sh, (nx + 5, ny + 7), n_sh)
    n_sc = n_sc.filter(ImageFilter.GaussianBlur(radius=6))
    tile2 = Image.alpha_composite(tile2, n_sc)
    tile2.paste(num2_s, (nx, ny), num2_s)
    tile2.convert("RGB").save(nodpi / "ic_game_dd2.png", "PNG", optimize=True)

    print(f"Generated authentic DD1 & DD2 port icons in {nodpi}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
