#!/usr/bin/env python3
"""Generates Lensport's app icon for Linux, Android (vector) and Windows.

Master artwork is "Interlock Bold" (cream #FFF6F0 + deep violet #1C1033):
a phone and a computer screen linked as one continuous two-color mark.
Requires pycairo + Pillow.
"""
import os, math
import cairo
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
S = 1024

BG = '#FFF6F0'
FG = '#1C1033'

SVG = '''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1024 1024" width="1024" height="1024">
  <rect x="32" y="32" width="960" height="960" rx="216" fill="#FFF6F0"/>
  <g fill="none" stroke="#1C1033" stroke-width="88">
    <rect x="212" y="176" width="300" height="532" rx="92"/>
    <rect x="392" y="500" width="432" height="316" rx="92" stroke="#FFF6F0" stroke-width="148"/>
    <rect x="392" y="500" width="432" height="316" rx="92"/>
    <path d="M330 708H420Q512 708 512 616V590" stroke="#FFF6F0" stroke-width="148"/>
    <path d="M304 708H420Q512 708 512 616V560"/>
  </g>
  <circle cx="362" cy="316" r="68" fill="#1C1033"/>
</svg>
'''


def rounded_rect(ctx, x, y, w, h, r):
    ctx.new_sub_path()
    ctx.arc(x + w - r, y + r, r, -math.pi / 2, 0)
    ctx.arc(x + w - r, y + h - r, r, 0, math.pi / 2)
    ctx.arc(x + r, y + h - r, r, math.pi / 2, math.pi)
    ctx.arc(x + r, y + r, r, math.pi, 3 * math.pi / 2)
    ctx.close_path()


def hex_rgb(h):
    h = h.lstrip('#')
    return tuple(int(h[i:i + 2], 16) / 255 for i in (0, 2, 4))


def stroke(ctx, color, width):
    ctx.set_source_rgb(*hex_rgb(color))
    ctx.set_line_width(width)
    ctx.stroke()


def render_master():
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, S, S)
    ctx = cairo.Context(surf)

    # cream rounded tile
    rounded_rect(ctx, 32, 32, 960, 960, 216)
    ctx.set_source_rgb(*hex_rgb(BG))
    ctx.fill()

    # phone outline
    rounded_rect(ctx, 212, 176, 300, 532, 92)
    stroke(ctx, FG, 88)

    # monitor outline with cream cut-out for the interlock
    rounded_rect(ctx, 392, 500, 432, 316, 92)
    stroke(ctx, BG, 148)
    rounded_rect(ctx, 392, 500, 432, 316, 92)
    stroke(ctx, FG, 88)

    # link path: cream cut-out then violet stroke
    ctx.move_to(330, 708)
    ctx.line_to(420, 708)
    ctx.curve_to(481.33, 708, 512, 677.33, 512, 616)
    ctx.line_to(512, 590)
    stroke(ctx, BG, 148)

    ctx.move_to(304, 708)
    ctx.line_to(420, 708)
    ctx.curve_to(481.33, 708, 512, 677.33, 512, 616)
    ctx.line_to(512, 560)
    stroke(ctx, FG, 88)

    # camera lens dot
    ctx.arc(362, 316, 68, 0, 2 * math.pi)
    ctx.set_source_rgb(*hex_rgb(FG))
    ctx.fill()

    surf.flush()
    buf = surf.get_data()
    return Image.frombuffer('RGBA', (S, S), bytes(buf), 'raw', 'BGRA', surf.get_stride(), 1).copy()


def main():
    master = render_master()

    os.makedirs(os.path.join(ROOT, "assets/icon"), exist_ok=True)
    master.save(os.path.join(ROOT, "assets/icon/pocketcam-1024.png"))
    with open(os.path.join(ROOT, "assets/icon/pocketcam.svg"), "w") as f:
        f.write(SVG)

    # ---- Linux hicolor icons ----
    linux_base = os.path.join(ROOT, "linux/icons/hicolor")
    scalable = os.path.join(linux_base, "scalable/apps")
    os.makedirs(scalable, exist_ok=True)
    with open(os.path.join(scalable, "pocketcam.svg"), "w") as f:
        f.write(SVG)
    for sz in (16, 24, 32, 48, 64, 128, 256, 512):
        d = os.path.join(linux_base, f"{sz}x{sz}/apps")
        os.makedirs(d, exist_ok=True)
        master.resize((sz, sz), Image.LANCZOS).save(os.path.join(d, "pocketcam.png"))

    # ---- Windows .ico + png ----
    win_dir = os.path.join(ROOT, "windows")
    os.makedirs(win_dir, exist_ok=True)
    master.save(os.path.join(win_dir, "pocketcam.ico"), format="ICO",
                sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    master.resize((256, 256), Image.LANCZOS).save(os.path.join(win_dir, "pocketcam.png"))
    print("icons written")


if __name__ == "__main__":
    main()
