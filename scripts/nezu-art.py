#!/usr/bin/env python3
"""Fetch & center-crop album art to 160x160 little-endian RGB565 bytes on stdout."""
import io
import os
import sys
import urllib.parse
import urllib.request
from array import array
from PIL import Image

SIZE = 160


def load_bytes(url: str) -> bytes:
    if url.startswith("file://"):
        path = urllib.parse.unquote(url[7:])
        if not os.path.isfile(path):
            return b""
        with open(path, "rb") as f:
            return f.read(16 * 1024 * 1024)
    if url.startswith("http://") or url.startswith("https://"):
        req = urllib.request.Request(url, headers={"User-Agent": "nezu/1.0"})
        with urllib.request.urlopen(req, timeout=8) as resp:
            return resp.read(8 * 1024 * 1024)
    return b""


def main() -> int:
    if len(sys.argv) < 2 or not sys.argv[1]:
        return 1
    raw = load_bytes(sys.argv[1])
    if not raw:
        return 2

    img = Image.open(io.BytesIO(raw)).convert("RGB")
    w, h = img.size
    side = min(w, h)
    x0 = (w - side) // 2
    y0 = (h - side) // 2
    img = img.crop((x0, y0, x0 + side, y0 + side))
    img = img.resize((SIZE, SIZE), Image.Resampling.LANCZOS)

    rgb = img.tobytes()
    out = array("H")
    for i in range(0, len(rgb), 3):
        r = rgb[i]
        g = rgb[i + 1]
        b = rgb[i + 2]
        out.append(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3))

    if sys.byteorder != "little":
        out.byteswap()
    sys.stdout.buffer.write(out.tobytes())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
