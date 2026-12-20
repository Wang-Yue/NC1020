#!/usr/bin/env python3
"""Convert the headless driver's 160x80 P4 PBM dumps to scaled PNGs."""
import struct
import sys
import zlib


def read_pbm(path):
    with open(path, "rb") as f:
        data = f.read()
    parts = data.split(b"\n", 2)
    w, h = map(int, parts[1].split())
    return w, h, parts[2]


def write_png(path, w, h, bits, scale):
    stride = (w + 7) // 8
    rows = []
    for y in range(h):
        row = bytearray()
        for x in range(w):
            on = bits[y * stride + x // 8] & (0x80 >> (x % 8))
            row += (b"\x00" if on else b"\xff") * scale
        rows.extend([b"\x00" + bytes(row)] * scale)
    raw = b"".join(rows)

    def chunk(kind, payload):
        body = kind + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body))

    ihdr = struct.pack(">IIBBBBB", w * scale, h * scale, 8, 0, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", zlib.compress(raw)))
        f.write(chunk(b"IEND", b""))


def main():
    scale = 3
    for src in sys.argv[1:]:
        w, h, bits = read_pbm(src)
        write_png(src.rsplit(".", 1)[0] + ".png", w, h, bits, scale)


if __name__ == "__main__":
    main()
