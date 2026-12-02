#!/usr/bin/env python3
"""Generate a clean 512x512 PNG icon0.png without external dependencies."""

import struct
import sys
import zlib
from pathlib import Path


def write_png_rgba(path: Path, width: int, height: int, pixels: bytes) -> None:
    """Write raw RGBA pixel data as a valid PNG file."""
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    raw_rows = bytearray()
    stride = width * 4
    for y in range(height):
        raw_rows.append(0)  # Filter type 0 (None)
        raw_rows.extend(pixels[y * stride : (y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png_bytes = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw_rows), level=6))
        + chunk(b"IEND", b"")
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png_bytes)


def render_icon(width: int = 512, height: int = 512) -> bytes:
    """Render a dark PlayStation-inspired gradient emblem for P5PSP."""
    buf = bytearray(width * height * 4)
    cx, cy = width // 2, height // 2
    for y in range(height):
        for x in range(width):
            idx = (y * width + x) * 4
            dx = (x - cx) / (width * 0.5)
            dy = (y - cy) / (height * 0.5)
            dist = (dx * dx + dy * dy) ** 0.5

            # Deep midnight navy to electric PS blue radial accent.
            r = int(max(8, min(255, 16 + (1.0 - min(dist, 1.0)) * 28)))
            g = int(max(12, min(255, 22 + (1.0 - min(dist, 1.0)) * 84)))
            b = int(max(28, min(255, 48 + (1.0 - min(dist, 1.0)) * 185)))

            # Crisp inner ring border to frame the P5PSP title icon.
            if 0.62 <= dist <= 0.65:
                r, g, b = 120, 200, 255
            buf[idx : idx + 4] = bytes((r, g, b, 255))
    return bytes(buf)


def main() -> int:
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("ps5/sce_sys/icon0.png")
    write_png_rgba(out, 512, 512, render_icon())
    print(f"Generated {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
