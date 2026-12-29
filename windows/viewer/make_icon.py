"""Writes hfview.ico: mid grey with fine detail standing out, as the view looks."""
import io
import pathlib
import struct
import zlib


def png(size):
    rows = []
    c = size / 2
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            r2 = (x - c + 0.5) ** 2 + (y - c + 0.5) ** 2
            v = 128
            ring = abs(r2 ** 0.5 - size * 0.30)
            if ring < size * 0.035:
                v = 235
            elif ring < size * 0.07:
                v = 70
            if (x - size * 0.72) ** 2 + (y - size * 0.28) ** 2 < (size * 0.06) ** 2:
                v = 20
            corner = min(x, y, size - 1 - x, size - 1 - y)
            a = 255 if corner >= size * 0.06 else 0
            row += bytes([v, v, v, a])
        rows.append(bytes(row))
    raw = b"".join(rows)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


sizes = [16, 24, 32, 48, 64, 256]
images = [png(s) for s in sizes]
out = io.BytesIO()
out.write(struct.pack("<HHH", 0, 1, len(sizes)))
offset = 6 + 16 * len(sizes)
for s, data in zip(sizes, images):
    out.write(struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(data), offset))
    offset += len(data)
for data in images:
    out.write(data)
pathlib.Path(__file__).with_name("hfview.ico").write_bytes(out.getvalue())
