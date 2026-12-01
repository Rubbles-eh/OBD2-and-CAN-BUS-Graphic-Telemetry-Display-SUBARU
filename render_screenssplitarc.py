#!/usr/bin/env python3
"""
render_screens.py - render README "screenshots" of the telemetry display pages.

Reads the same RGB565 header files the firmware uses (bg_gauges.h, bg_text.h, icons_warn.h),
reproduces the firmware's demo-mode data at a chosen time, and draws each page exactly where
the firmware does (same coordinates, colours and thresholds as main.cpp).

    pip install pillow numpy
    python render_screens.py                       # looks in ./include, writes ./docs/screenshots
    python render_screens.py --inc src --out docs/img --scale 2 --t 4.5

Notes
  * Layout, colours and values match the firmware. Glyph shapes are approximated with TrueType
    fonts (the TFT_eSPI bitmap fonts can't be loaded by Pillow), so text looks very close but is
    not pixel-identical to the real panel.
  * The gauges page's g-force widget is a separate class and is not drawn here.
  * If a header is missing, that background is drawn black / sprites are skipped.
"""
import argparse
import math
import os
import re
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 320, 480
HDR_H = 30

# ---- colours (RGB565 values from the firmware / TFT_eSPI) ----
TFT_WHITE, TFT_RED, TFT_GREEN = 0xFFFF, 0xF800, 0x07E0
TFT_YELLOW, TFT_CYAN, TFT_ORANGE = 0xFFE0, 0x07FF, 0xFDA0
TFT_SKYBLUE, TFT_MAGENTA = 0x867D, 0xF81F
C_TRACK, C_DIM = 0x2946, 0x7BEF
DTC_COLOR = TFT_YELLOW

RPM_WARN, RPM_REDLINE = 6000.0, 6500.0
BOOST_MIN, BOOST_MAX = -15.0, 25.0
BOOST_A0, BOOST_A1 = 50, 292
BOOST_TOP, VAC_TOP = 140, 220          # split arc: left = boost, right = vacuum, small gap at 12 o'clock
C_VAC = TFT_CYAN                       # vacuum fill colour
OIL_WARN_PSI, COOLANT_WARN_F = 10.0, 235.0
CAN_STATE_COLOR = TFT_MAGENTA          # demo mode reports state 3

# Text page geometry (matches main.cpp)
TXT_RIGHT = 312
TXT_CY = [72, 130, 197, 260]
OIL_C, CLT_C, CEL_C = (48, 319), (159, 319), (266, 317)
RG_DTC = (14, 388, 288, 84)
KEY = 0xE811                           # ICON_KEY: transparent colour in the sprites


# ------------------------------------------------------------------ helpers
def rgb(c565):
    r, g, b = (c565 >> 11) & 31, (c565 >> 5) & 63, c565 & 31
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def swap16(a):
    a = a.astype(np.uint16)
    return ((a >> 8) | (a << 8)).astype(np.uint16)


def load_array(path, name=None):
    """Return the first (or named) uint16 array in a C header as a numpy array."""
    txt = open(path, "r", errors="ignore").read()
    out = {}
    for m in re.finditer(r"uint16_t\s+(\w+)\s*\[[^\]]*\]\s*(?:PROGMEM)?\s*=\s*\{(.*?)\};", txt, re.S):
        vals = re.findall(r"0[xX][0-9A-Fa-f]{1,4}", m.group(2))
        out[m.group(1)] = np.array([int(v, 16) for v in vals], dtype=np.uint16)
    defs = {k: int(v) for k, v in re.findall(r"#define\s+(ICON_\w+)\s+(\d+)", txt)}
    return out, defs


def to_image(arr, w, h, swapped):
    a = swap16(arr) if swapped else arr
    a = a[: w * h].reshape(h, w)
    r, g, b = (a >> 11) & 31, (a >> 5) & 63, a & 31
    img = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)
    return Image.fromarray(img, "RGB")


def to_rgba(arr, w, h, swapped, key=KEY):
    a = swap16(arr) if swapped else arr
    a = a[: w * h].reshape(h, w)
    r, g, b = (a >> 11) & 31, (a >> 5) & 63, a & 31
    rgbimg = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)
    alpha = np.where(a == key, 0, 255).astype(np.uint8)
    return Image.fromarray(np.dstack([rgbimg, alpha]), "RGBA")


def find_font(user, bold=True):
    cands = [user] if user else []
    cands += [
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "C:/Windows/Fonts/arialbd.ttf",
        "/Library/Fonts/Arial Bold.ttf",
        "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
    ]
    for c in cands:
        if c and os.path.exists(c):
            return c
    return None


class Fonts:
    def __init__(self, path):
        self.path = path

    def get(self, size):
        if self.path:
            return ImageFont.truetype(self.path, size)
        try:
            return ImageFont.load_default(size)
        except TypeError:
            return ImageFont.load_default()


# ------------------------------------------------------------------ demo data (same maths as demoUpdate)
def demo_values(t):
    load = 0.5 + 0.5 * math.sin(t * 0.5)
    thr = 100.0 * (0.5 + 0.5 * math.sin(t * 0.5 + 0.4))
    rpm = 900.0 + 5800.0 * load + 80.0 * math.sin(t * 9.0)
    kph = 5.0 + 175.0 * (0.5 + 0.5 * math.sin(t * 0.3))
    psi = -10.0 + 26.0 * (thr / 100.0)
    cool_c = 88.0 + 28.0 * (0.5 + 0.5 * math.sin(t * 0.07))
    brake = 80.0 if math.sin(t * 0.5 + 3.6) > 0.85 else 0.0
    afr = 14.7 - 2.5 * (thr / 100.0) + 0.3 * math.sin(t * 2.0)
    return dict(
        speed_mph=kph * 0.621371,
        rpm=round(rpm / 10.0) * 10.0,
        boost_psi=psi,
        coolant_f=cool_c * 1.8 + 32.0,
        oil_psi=25.0 + 45.0 * load,
        brake=brake,
        throttle=thr,
        afr=afr,
        cel=math.sin(t * 0.2) > 0.7,
    )


def col_rpm(v):
    return TFT_RED if v >= RPM_REDLINE else (TFT_ORANGE if v >= RPM_WARN else TFT_CYAN)


def col_boost(v):
    return TFT_SKYBLUE if v <= 0 else (TFT_GREEN if v < 15 else (TFT_ORANGE if v < 20 else TFT_RED))


# ------------------------------------------------------------------ drawing primitives
SS = 4  # supersample factor for the arc


def draw_arc(img, cx, cy, r_out, r_in, a0, a1, color):
    """TFT_eSPI-style arc: 0 deg = 6 o'clock, clockwise on screen."""
    if a1 <= a0:
        return
    big = Image.new("L", (img.width * SS, img.height * SS), 0)
    d = ImageDraw.Draw(big)
    n = max(8, int((a1 - a0) * 1.5))
    outer, inner = [], []
    for i in range(n + 1):
        a = math.radians(a0 + (a1 - a0) * i / n)
        s, c = math.sin(a), math.cos(a)
        outer.append(((cx - r_out * s) * SS, (cy + r_out * c) * SS))
        inner.append(((cx - r_in * s) * SS, (cy + r_in * c) * SS))
    d.polygon(outer + inner[::-1], fill=255)
    mask = big.resize(img.size, Image.LANCZOS)
    img.paste(Image.new("RGB", img.size, rgb(color)), (0, 0), mask)


def text(d, xy, s, font, color, anchor):
    d.text(xy, s, font=font, fill=rgb(color), anchor=anchor)


# ------------------------------------------------------------------ pages
def render_gauges(bg, v, fonts):
    img = bg.copy()
    d = ImageDraw.Draw(img)

    # split boost / vacuum arc (track + fill). Both arcs are empty at 0 psi and fill toward the top.
    #   left  = boost  (+psi): BOOST_A0 -> BOOST_TOP, yellow
    #   right = vacuum (-psi): BOOST_A1 back down to VAC_TOP, cyan
    cx, cy, r, ir = 160, 150, 146, 124
    draw_arc(img, cx, cy, r, ir, BOOST_A0, BOOST_TOP, C_TRACK)
    draw_arc(img, cx, cy, r, ir, VAC_TOP, BOOST_A1, C_TRACK)
    psi = v["boost_psi"]
    if psi > 0:
        f = min(1.0, max(0.0, psi / BOOST_MAX))
        e = BOOST_A0 + int((BOOST_TOP - BOOST_A0) * f)
        if e > BOOST_A0:
            draw_arc(img, cx, cy, r, ir, BOOST_A0, e, TFT_YELLOW)
    elif psi < 0:
        f = min(1.0, max(0.0, psi / BOOST_MIN))          # both negative -> positive fraction
        e = BOOST_A1 - int((BOOST_A1 - VAC_TOP) * f)
        if e < BOOST_A1:
            draw_arc(img, cx, cy, r, ir, e, BOOST_A1, C_VAC)
    d = ImageDraw.Draw(img)

    # header text + link dot
    text(d, (10, HDR_H // 2), "GAUGES", fonts.get(15), TFT_WHITE, "lm")
    text(d, (282, HDR_H // 2), "1/2", fonts.get(15), TFT_WHITE, "rm")
    d.ellipse((296, HDR_H // 2 - 6, 308, HDR_H // 2 + 6), fill=rgb(CAN_STATE_COLOR))

    # boost value in the red/black box: biggest font that fits 118 x 66
    s = f"{v['boost_psi']:.1f}"
    for size in (46, 34, 24, 17):
        fnt = fonts.get(size)
        l, t_, rr, b = d.textbbox((0, 0), s, font=fnt)
        if (rr - l) <= 118 and (b - t_) <= 66:
            break
    text(d, (208, 246), s, fnt, TFT_WHITE, "mm")

    # RPM / AFR readouts
    text(d, (114, 321 + 19), f"{int(v['rpm'])}", fonts.get(32), TFT_WHITE, "lm")
    text(d, (114, 432 + 19), f"{v['afr']:.1f}", fonts.get(32), TFT_WHITE, "lm")

    # throttle / brake bars
    def bar(band_y, val, color):
        w = int(320 * min(1.0, max(0.0, val / 100.0)))
        if w > 0:
            d.rectangle((0, band_y, 61 + w - 1, band_y + 18), fill=rgb(color))
        for x in (60, 160, 260):
            d.rectangle((x, band_y + 1, x + 1, band_y + 11), fill=rgb(TFT_WHITE))

    bar(282, v["throttle"], TFT_GREEN)
    # bar(398, v["brake"], TFT_RED)
    return img


DTC_DEMO = ["P0420", "P0171", "P0301", "P0133"]


def render_text(bg, v, fonts, icons):
    img = bg.copy()
    d = ImageDraw.Draw(img)

    text(d, (10, HDR_H // 2), "DATA", fonts.get(15), TFT_WHITE, "lm")
    text(d, (282, HDR_H // 2), "2/2", fonts.get(15), TFT_WHITE, "rm")
    d.ellipse((296, HDR_H // 2 - 6, 308, HDR_H // 2 + 6), fill=rgb(CAN_STATE_COLOR))

    rows = [
        (f"{int(round(v['speed_mph']))}", TFT_WHITE),
        (f"{int(v['rpm'])}", col_rpm(v["rpm"])),
        (f"{v['boost_psi']:.1f}", col_boost(v["boost_psi"])),
        (f"{v['afr']:.1f}", TFT_YELLOW),
    ]
    big = fonts.get(50)
    for (s, c), cy in zip(rows, TXT_CY):
        text(d, (TXT_RIGHT, cy), s, big, c, "rm")

    # warning lights
    oil_warn = v["oil_psi"] < OIL_WARN_PSI
    clt_warn = v["coolant_f"] >= COOLANT_WARN_F

    def paste_icon(key, center, size):
        ic = icons.get(key)
        if ic is None:
            return False
        img.paste(ic, (center[0] - ic.width // 2, center[1] - ic.height // 2), ic)
        return True

    if not paste_icon("oil_red" if oil_warn else "oil_green", OIL_C, 40):
        d.ellipse((OIL_C[0] - 18, OIL_C[1] - 18, OIL_C[0] + 18, OIL_C[1] + 18),
                  fill=rgb(TFT_RED if oil_warn else TFT_GREEN))
    if not paste_icon("coolant_red" if clt_warn else "coolant_green", CLT_C, 40):
        d.ellipse((CLT_C[0] - 18, CLT_C[1] - 18, CLT_C[0] + 18, CLT_C[1] + 18),
                  fill=rgb(TFT_RED if clt_warn else TFT_GREEN))
    if v["cel"] and not paste_icon("cel_red", CEL_C, 68):
        d.rounded_rectangle((CEL_C[0] - 32, CEL_C[1] - 26, CEL_C[0] + 32, CEL_C[1] + 26), 8,
                            outline=rgb(TFT_RED), width=3)
        text(d, CEL_C, "!", fonts.get(30), TFT_RED, "mm")

    # confirmed DTCs, centred in the bottom box (only while the CEL is on)
    if v["cel"]:
        x0, y0, w, h = RG_DTC
        small = fonts.get(24)
        codes = DTC_DEMO[:6]
        per_row, row_h, gap = 3, 34, 18
        nrows = (len(codes) + per_row - 1) // per_row
        y = y0 + (h - nrows * row_h) // 2 + row_h // 2
        for r_i in range(nrows):
            chunk = codes[r_i * per_row:(r_i + 1) * per_row]
            widths = [d.textlength(c, font=small) for c in chunk]
            total = sum(widths) + gap * (len(chunk) - 1)
            x = x0 + (w - total) / 2
            for c, wd in zip(chunk, widths):
                text(d, (x, y + r_i * row_h), c, small, DTC_COLOR, "lm")
                x += wd + gap
    return img


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--inc", default="include", help="folder with bg_gauges.h, bg_text.h, icons_warn.h")
    ap.add_argument("--out", default="docs/screenshots", help="output folder")
    ap.add_argument("--t", type=float, default=4.5, help="demo time (s); CEL is on for t in ~3.9..11.8")
    ap.add_argument("--scale", type=int, default=1, help="integer upscale for the PNGs")
    ap.add_argument("--font", default=None, help="TTF for text (default: Liberation/DejaVu/Arial Bold)")
    ap.add_argument("--bg-swapped", action="store_true", help="backgrounds are byte-swapped (GAUGE_BG_SWAP=false)")
    ap.add_argument("--icon-swapped", action="store_true", help="icons are byte-swapped (ICON_BYTESWAP=true)")
    ap.add_argument("--dot", default="40x40", help="oil/coolant sprite size WxH")
    ap.add_argument("--cel", default="68x56", help="CEL sprite size WxH")
    a = ap.parse_args()

    fonts = Fonts(find_font(a.font))
    if not fonts.path:
        print("warning: no TrueType font found; pass --font /path/to/font.ttf", file=sys.stderr)

    def bg_from(fname, arrname):
        p = os.path.join(a.inc, fname)
        if not os.path.exists(p):
            print(f"warning: {p} not found, using black background", file=sys.stderr)
            return Image.new("RGB", (W, H), (0, 0, 0))
        arrs, _ = load_array(p)
        arr = arrs[arrname] if arrname in arrs else next(iter(arrs.values()))
        if arr.size != W * H:
            sys.exit(f"{fname}: expected {W*H} entries, found {arr.size}")
        return to_image(arr, W, H, a.bg_swapped)

    bg_g = bg_from("bg_gauges.h", "bg_gauges")
    bg_t = bg_from("bg_text.h", "bg_text")

    icons = {}
    ip = os.path.join(a.inc, "icons_warn.h")
    if os.path.exists(ip):
        arrs, defs = load_array(ip)
        dw, dh = (defs.get("ICON_DOT_W"), defs.get("ICON_DOT_H")) if "ICON_DOT_W" in defs else map(int, a.dot.split("x"))
        cw, ch = (defs.get("ICON_CEL_W"), defs.get("ICON_CEL_H")) if "ICON_CEL_W" in defs else map(int, a.cel.split("x"))
        for key, name, (w, h) in [
            ("oil_green", "ico_oil_green", (dw, dh)), ("oil_red", "ico_oil_red", (dw, dh)),
            ("coolant_green", "ico_coolant_green", (dw, dh)), ("coolant_red", "ico_coolant_red", (dw, dh)),
            ("cel_red", "ico_cel_red", (cw, ch)),
        ]:
            if name in arrs:
                icons[key] = to_rgba(arrs[name], w, h, a.icon_swapped)
            else:
                print(f"warning: {name} not in icons_warn.h", file=sys.stderr)
    else:
        print(f"warning: {ip} not found, using plain circles", file=sys.stderr)

    v = demo_values(a.t)
    print("demo values @ t=%.1f: %s" % (a.t, {k: (round(x, 1) if isinstance(x, float) else x) for k, x in v.items()}))

    os.makedirs(a.out, exist_ok=True)
    shots = {
        "screenshot_gauges.png": render_gauges(bg_g, v, fonts),
        "screenshot_data.png": render_text(bg_t, v, fonts, icons),
    }
    both = Image.new("RGB", (W * 2 + 20, H), (24, 24, 24))
    both.paste(shots["screenshot_gauges.png"], (0, 0))
    both.paste(shots["screenshot_data.png"], (W + 20, 0))
    shots["screenshot_both.png"] = both

    for name, im in shots.items():
        if a.scale > 1:
            im = im.resize((im.width * a.scale, im.height * a.scale), Image.NEAREST)
        path = os.path.join(a.out, name)
        im.save(path)
        print("wrote", path)


if __name__ == "__main__":
    main()
