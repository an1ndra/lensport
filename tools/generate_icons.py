#!/usr/bin/env python3
"""Generates PocketCam's app icon for Linux, Android (vector) and Windows.

Master artwork is "Phone Inside" in exactly two colours: electric ultramarine
#2B17E6 and volt lime #D8FF3E. A camera phone is nested inside a laptop screen.
Requires pycairo + Pillow.
"""
import os, math
import cairo
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
S = 1024

BG = '#2B17E6'
FG = '#D8FF3E'

SVG = '''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1024 1024" width="1024" height="1024">
  <rect x="32" y="32" width="960" height="960" rx="216" fill="#2B17E6"/>
  <rect x="144" y="192" width="736" height="560" rx="88" fill="#D8FF3E"/>
  <rect x="104" y="784" width="816" height="80" rx="40" fill="#D8FF3E"/>
  <rect x="362" y="248" width="300" height="456" rx="72" fill="#2B17E6"/>
  <circle cx="512" cy="392" r="96" fill="#D8FF3E"/>
  <circle cx="512" cy="392" r="40" fill="#2B17E6"/>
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


def fill(ctx, h):
    ctx.set_source_rgb(*hex_rgb(h))


def render_master():
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, S, S)
    ctx = cairo.Context(surf)

    # ultramarine tile
    rounded_rect(ctx, 32, 32, 960, 960, 216)
    fill(ctx, BG)
    ctx.fill()

    # laptop screen + base
    rounded_rect(ctx, 144, 192, 736, 560, 88)
    fill(ctx, FG)
    ctx.fill()
    rounded_rect(ctx, 104, 784, 816, 80, 40)
    fill(ctx, FG)
    ctx.fill()

    # phone nested in the screen
    rounded_rect(ctx, 362, 248, 300, 456, 72)
    fill(ctx, BG)
    ctx.fill()

    # phone camera lens
    ctx.arc(512, 392, 96, 0, 2 * math.pi)
    fill(ctx, FG)
    ctx.fill()
    ctx.arc(512, 392, 40, 0, 2 * math.pi)
    fill(ctx, BG)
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
