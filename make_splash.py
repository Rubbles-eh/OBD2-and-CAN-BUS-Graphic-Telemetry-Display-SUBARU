#!/usr/bin/env python3
"""
Convert a TIFF/PNG frame sequence (or an AVI) into include/splash_anim.h for the WRX display.

  pip install pillow numpy            (AVI input also needs ffmpeg on PATH, or opencv-python)

Examples
  # full-screen 320x480 render where the art only occupies a band: crop it automatically,
  # keep it at its original on-screen position and 1:1 pixels
  python make_splash.py frames/ --autocrop --src-fps 30 --fps 15 --max-kb <set size> -o include/splash_anim.h
  # or give the box yourself (source pixels: X Y W H)
  python make_splash.py frames/ --crop 0 110 320 160 --src-fps 30 --fps 15
  # scale into a box instead (no crop)
  python make_splash.py intro.avi --w 240 --h 240 --fps 15

Output is plain RGB565 (r<<11|g<<5|b) in uint16_t arrays, the same convention as bg_gauges.h,
so tft.setSwapBytes(true) is the right setting on the display side.
"""
import argparse, glob, os, re, shutil, subprocess, sys, tempfile
import numpy as np
from PIL import Image

SCREEN_W, SCREEN_H = 320, 480
BAR_TOP = 425                      # boot progress bar starts at y=430; keep art above this


def natural_key(s):
    return [int(t) if t.isdigit() else t.lower() for t in re.split(r'(\d+)', s)]


def frames_from_dir(d):
    files = []
    for ext in ('tif', 'tiff', 'png', 'bmp', 'jpg'):
        files += glob.glob(os.path.join(d, f'*.{ext}')) + glob.glob(os.path.join(d, f'*.{ext.upper()}'))
    files = sorted(set(files), key=natural_key)
    if not files:
        sys.exit(f'no image frames found in {d}')
    return files


def frames_from_video(path, tmp):
    fps = None
    if shutil.which('ffmpeg'):
        subprocess.run(['ffmpeg', '-loglevel', 'error', '-i', path,
                        os.path.join(tmp, 'f%05d.png')], check=True)
        if shutil.which('ffprobe'):
            r = subprocess.run(['ffprobe', '-v', '0', '-select_streams', 'v:0', '-show_entries',
                                'stream=r_frame_rate', '-of', 'csv=p=0', path],
                               capture_output=True, text=True)
            try:
                n, d = r.stdout.strip().split('/')
                fps = float(n) / float(d)
            except Exception:
                pass
    else:
        try:
            import cv2
        except ImportError:
            sys.exit('AVI input needs ffmpeg on PATH or opencv-python (pip install opencv-python)')
        cap = cv2.VideoCapture(path)
        fps = cap.get(cv2.CAP_PROP_FPS) or None
        i = 0
        while True:
            ok, fr = cap.read()
            if not ok:
                break
            cv2.imwrite(os.path.join(tmp, f'f{i:05d}.png'), fr)
            i += 1
    return sorted(glob.glob(os.path.join(tmp, '*.png')), key=natural_key), fps


def flatten(path, bg):
    im = Image.open(path)
    im.seek(0)                                     # first page of multi-page TIFFs
    im = im.convert('RGBA')
    canvas = Image.new('RGBA', im.size, bg + (255,))
    canvas.alpha_composite(im)                     # flatten alpha onto the background colour
    return canvas.convert('RGB')


def find_bbox(paths, bg, thresh, margin):
    """Union bounding box of every pixel that differs from the background in any frame."""
    x0 = y0 = 10 ** 9
    x1 = y1 = -1
    bga = np.array(bg, dtype=np.int16)
    for p in paths:
        a = np.asarray(flatten(p, bg), dtype=np.int16)
        m = np.abs(a - bga).max(axis=2) > thresh
        if not m.any():
            continue
        ys, xs = np.where(m.any(axis=1))[0], np.where(m.any(axis=0))[0]
        x0, x1 = min(x0, xs[0]), max(x1, xs[-1])
        y0, y1 = min(y0, ys[0]), max(y1, ys[-1])
    if x1 < 0:
        sys.exit('autocrop found nothing different from the background colour (check --bg / --thresh)')
    H, W = a.shape[:2]
    x0, y0 = max(0, x0 - margin), max(0, y0 - margin)
    x1, y1 = min(W - 1, x1 + margin), min(H - 1, y1 + margin)
    return x0, y0, x1 - x0 + 1, y1 - y0 + 1


def load(path, w, h, bg, box):
    im = flatten(path, bg).crop((box[0], box[1], box[0] + box[2], box[1] + box[3]))
    scale = min(w / im.width, h / im.height)       # fit inside w x h, keep aspect, pad
    nw, nh = max(1, round(im.width * scale)), max(1, round(im.height * scale))
    im = im.resize((nw, nh), Image.LANCZOS)
    out = Image.new('RGB', (w, h), bg)
    out.paste(im, ((w - nw) // 2, (h - nh) // 2))
    return out


def to565(im):
    a = np.asarray(im, dtype=np.uint16)
    return ((a[..., 0] >> 3) << 11) | ((a[..., 1] >> 2) << 5) | (a[..., 2] >> 3)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('src', help='folder of TIFF/PNG frames, or an .avi')
    ap.add_argument('-o', '--out', default='splash_anim.h')
    ap.add_argument('--crop', type=int, nargs=4, metavar=('X', 'Y', 'W', 'H'),
                    help='only use this box of the source frames (source pixels)')
    ap.add_argument('--autocrop', action='store_true',
                    help='crop to the area that differs from --bg in any frame')
    ap.add_argument('--margin', type=int, default=2, help='extra px around the autocrop box (default 2)')
    ap.add_argument('--thresh', type=int, default=8, help='autocrop: per-channel difference that counts as art (default 8)')
    ap.add_argument('--w', type=int, help='animation width in px (default: source width, max 320)')
    ap.add_argument('--h', type=int, help='animation height in px (default: source height)')
    ap.add_argument('--x', type=int, help='left edge on screen (default: centred)')
    ap.add_argument('--y', type=int, help=f'top edge on screen (default: centred above y={BAR_TOP})')
    ap.add_argument('--src-fps', type=float, help='source frame rate (needed for frame folders; AVI is auto-detected)')
    ap.add_argument('--fps', type=float, default=15, help='playback frame rate on the display (default 15)')
    ap.add_argument('--max-frames', type=int, default=0, help='stop after this many output frames')
    ap.add_argument('--bg', default='000000', help='background hex colour for alpha/padding (default 000000)')
    ap.add_argument('--no-loop', action='store_true', help='hold the last frame instead of looping')
    ap.add_argument('--max-kb', type=int, default=4096, help='abort if frame data exceeds this many KB (default 4096)')
    a = ap.parse_args()

    bg = tuple(int(a.bg[i:i + 2], 16) for i in (0, 2, 4))
    tmp = None
    src_fps = a.src_fps
    if os.path.isdir(a.src):
        files = frames_from_dir(a.src)
    else:
        tmp = tempfile.mkdtemp()
        files, vfps = frames_from_video(a.src, tmp)
        src_fps = src_fps or vfps
        if not files:
            sys.exit('no frames decoded from video')
    if not src_fps:
        src_fps = a.fps
        print(f'note: source fps unknown, assuming it already equals --fps ({a.fps:g})')

    # pick source frames so playback speed stays correct at the lower display rate
    picks, k = [], 0
    while True:
        i = round(k * src_fps / a.fps)
        if i >= len(files):
            break
        picks.append(files[i])
        k += 1
        if a.max_frames and len(picks) >= a.max_frames:
            break

    first = Image.open(picks[0])
    sw, sh = first.size
    if a.crop:
        box = tuple(a.crop)
    elif a.autocrop:
        print('autocrop: scanning frames...')
        box = find_bbox(picks, bg, a.thresh, a.margin)
    else:
        box = (0, 0, sw, sh)
    cropped = box != (0, 0, sw, sh)
    if box[0] < 0 or box[1] < 0 or box[0] + box[2] > sw or box[1] + box[3] > sh:
        sys.exit(f'crop box {box} is outside the {sw}x{sh} source frame')
    if cropped:
        print(f'source {sw}x{sh}, crop box x={box[0]} y={box[1]} w={box[2]} h={box[3]}')

    # If the source has the screen's 2:3 shape, treat it as a full-screen render: scale it to
    # 320x480 and put the cropped piece back exactly where it sat in the source.
    f = SCREEN_W / sw if abs(sw / sh - SCREEN_W / SCREEN_H) < 0.01 else None
    if cropped and f and not (a.w or a.h):
        w, h = min(round(box[2] * f), SCREEN_W), min(round(box[3] * f), SCREEN_H)
        dx, dy = round(box[0] * f), round(box[1] * f)
    else:
        w = min(a.w or box[2], SCREEN_W)
        h = min(a.h or box[3], SCREEN_H)
        dx = dy = None
    if dx is not None:
        x = a.x if a.x is not None else dx
        y = a.y if a.y is not None else dy
    else:
        x = a.x if a.x is not None else (SCREEN_W - w) // 2
        y = a.y if a.y is not None else max(0, (BAR_TOP - h) // 2)
    if y + h > BAR_TOP:
        print(f'warning: animation reaches y={y + h}, which overlaps the boot bar (starts at y={BAR_TOP + 5})')
    if x < 0 or x + w > SCREEN_W or y < 0 or y + h > SCREEN_H:
        sys.exit('animation does not fit on the 320x480 screen with these x/y/w/h values')

    kb = len(picks) * w * h * 2 // 1024
    print(f'{len(files)} source frames -> {len(picks)} output frames of {w}x{h} at {a.fps:g} fps = {kb} KB')
    if kb > a.max_kb:
        sys.exit(f'too big ({kb} KB > {a.max_kb} KB): lower --w/--h, --fps or --max-frames')

    with open(a.out, 'w') as f:
        f.write('// Generated by make_splash.py - do not edit by hand.\n')
        f.write('// Plain RGB565 (r<<11|g<<5|b); display with tft.setSwapBytes(true), like bg_gauges.h.\n')
        f.write('#pragma once\n#include <stdint.h>\n#ifndef PROGMEM\n#define PROGMEM\n#endif\n\n')
        f.write(f'#define SPL_W {w}\n#define SPL_H {h}\n#define SPL_X {x}\n#define SPL_Y {y}\n')
        f.write(f'#define SPL_FRAMES {len(picks)}\n#define SPL_FRAME_MS {round(1000 / a.fps)}\n')
        f.write(f'#define SPL_LOOP {0 if a.no_loop else 1}\n#define SPL_SWAP true\n')
        f.write(f'#define SPL_BG 0x{int(to565(Image.new("RGB", (1, 1), bg))[0, 0]):04X}\n\n')
        for n, p in enumerate(picks):
            px = to565(load(p, w, h, bg, box)).flatten()
            f.write(f'const uint16_t splash_f{n:03d}[SPL_W * SPL_H] PROGMEM = {{\n')
            for i in range(0, len(px), 16):
                f.write('  ' + ','.join(f'0x{v:04X}' for v in px[i:i + 16]) + ',\n')
            f.write('};\n')
            print(f'\r  frame {n + 1}/{len(picks)}', end='', flush=True)
        f.write('\nconst uint16_t* const splash_frames[SPL_FRAMES] = {\n')
        for n in range(len(picks)):
            f.write(f'  splash_f{n:03d},\n')
        f.write('};\n')
    print(f'\nwrote {a.out}  ->  put it in include/ (next to bg_gauges.h)')
    if tmp:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
