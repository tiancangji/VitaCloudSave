#!/usr/bin/env python3
"""Generate PS Vita 8-bit indexed PNG assets for VitaCloudSave LiveArea."""
import math
import struct
import zlib
from pathlib import Path

OUT_DIR = Path(__file__).resolve().parent.parent / "app" / "sce_sys"


def write_indexed_png(path: Path, width: int, height: int, rgb_pixels: list[tuple[int, int, int]]) -> None:
    """Quantize to <= 256 palette colors (PS Vita LiveArea requires 8-bit PNG) and save."""
    try:
        from PIL import Image
        img = Image.new("RGB", (width, height))
        img.putdata(rgb_pixels)
        pal = img.quantize(colors=256, method=Image.Quantize.MEDIANCUT)
        path.parent.mkdir(parents=True, exist_ok=True)
        pal.save(path, format="PNG", optimize=True)
        return
    except ImportError:
        pass

    # Pure-Python fallback: 6x6x6 web-safe cube + 40 blue/gold ramp = 256 colors
    palette = []
    for r in range(6):
        for g in range(6):
            for b in range(6):
                palette.append((r * 51, g * 51, b * 51))
    while len(palette) < 256:
        palette.append((0, 0, 0))

    def nearest(rgb):
        r, g, b = rgb
        return (round(r / 51) * 36) + (round(g / 51) * 6) + round(b / 51)

    rows = bytearray()
    for y in range(height):
        rows.append(0)
        base = y * width
        for x in range(width):
            rows.append(nearest(rgb_pixels[base + x]))

    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0)
    plte = b"".join(struct.pack("BBB", *c) for c in palette)
    idat = zlib.compress(bytes(rows), 9)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"PLTE", plte) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def bg_color(x: int, y: int, w: int, h: int) -> tuple[int, int, int]:
    k = y / max(h - 1, 1)
    r = 10 + k * 22
    g = 40 + k * 84
    b = 108 + k * 116
    # Subtle Vita wave highlight
    wave1 = math.sin(x * 0.015 + 0.6) * (h * 0.08) + h * 0.48
    wave2 = math.sin(x * 0.011 + 2.4) * (h * 0.09) + h * 0.68
    for wy, boost in ((wave1, 24), (wave2, 18)):
        d = abs(y - wy)
        if d < h * 0.14:
            f = (1.0 - d / (h * 0.14)) ** 2
            r += boost * f
            g += boost * 1.3 * f
            b += boost * 1.5 * f
    return (int(min(255, r)), int(min(255, g)), int(min(255, b)))


def make_icon0() -> None:
    w, h = 128, 128
    px = []
    for y in range(h):
        for x in range(w):
            r, g, b = bg_color(x, y, w, h)
            # Soft cloud shape in center
            cx, cy = 64, 62
            in_cloud = (
                ((x - (cx - 18)) ** 2 + (y - (cy + 8)) ** 2 <= 18 ** 2)
                or ((x - (cx + 18)) ** 2 + (y - (cy + 8)) ** 2 <= 18 ** 2)
                or ((x - cx) ** 2 + (y - (cy - 4)) ** 2 <= 24 ** 2)
                or (cx - 18 <= x <= cx + 18 and cy + 4 <= y <= cy + 26)
            )
            if in_cloud:
                r, g, b = 242, 248, 255
            # Gold PS+ emblem in bottom-right of cloud
            px0, py0 = 86, 86
            dist2 = (x - px0) ** 2 + (y - py0) ** 2
            if dist2 <= 20 ** 2:
                r, g, b = 242, 188, 28
                if (abs(x - px0) <= 3 and abs(y - py0) <= 10) or (abs(y - py0) <= 3 and abs(x - px0) <= 10):
                    r, g, b = 24, 42, 78
            px.append((r, g, b))
    write_indexed_png(OUT_DIR / "icon0.png", w, h, px)


def make_bg() -> None:
    w, h = 840, 500
    px = [bg_color(x, y, w, h) for y in range(h) for x in range(w)]
    write_indexed_png(OUT_DIR / "livearea" / "contents" / "bg.png", w, h, px)


def make_startup() -> None:
    w, h = 280, 158
    px = []
    for y in range(h):
        for x in range(w):
            r, g, b = 18, 86, 178
            if x < 3 or x >= w - 3 or y < 3 or y >= h - 3:
                r, g, b = 120, 215, 255
            # Gold '+' badge center
            cx, cy = w // 2, h // 2
            if (x - cx) ** 2 + (y - cy) ** 2 <= 34 ** 2:
                r, g, b = 242, 188, 28
                if (abs(x - cx) <= 6 and abs(y - cy) <= 18) or (abs(y - cy) <= 6 and abs(x - cx) <= 18):
                    r, g, b = 20, 40, 80
            px.append((r, g, b))
    write_indexed_png(OUT_DIR / "livearea" / "contents" / "startup.png", w, h, px)


def write_template_xml() -> None:
    xml = """<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="1">
  <livearea-background>
    <image>bg.png</image>
  </livearea-background>
  <gate>
    <startup-image>startup.png</startup-image>
  </gate>
</livearea>
"""
    p = OUT_DIR / "livearea" / "contents" / "template.xml"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(xml, encoding="utf-8")


if __name__ == "__main__":
    make_icon0()
    make_bg()
    make_startup()
    write_template_xml()
    print("LiveArea assets generated successfully.")
