"""Synthetic before/after DPX frames for testing the High frequency view in an app.

    python tools/make_test_frames.py OUT_DIR [--frames 5] [--width 2048] [--height 1080]

Writes OUT_DIR/before/hfv_test.NNNNNNN.dpx (a grainy picture with dust specks,
a hairline scratch and a faint stain) and OUT_DIR/after/... (the same picture
cleaned, except one soft, smeared "repair" patch and one speck left behind on
purpose). 10-bit RGB DPX, method A packing, big-endian, transfer and
colorimetric "printing density" like a film scan. No real footage is used.
"""
import argparse
import pathlib
import struct

import numpy as np


def write_dpx(path, rgb10):
    """rgb10: uint16 array (h, w, 3) of 10-bit code values."""
    h, w, _ = rgb10.shape
    r, g, b = (rgb10[..., c].astype(np.uint32) for c in range(3))
    words = (r << 22) | (g << 12) | (b << 2)
    image = words.astype(">u4").tobytes()
    offset = 2048
    hdr = bytearray(offset)
    struct.pack_into(">I", hdr, 0, 0x53445058)  # "SDPX"
    struct.pack_into(">I", hdr, 4, offset)
    hdr[8:16] = b"V2.0\0\0\0\0"
    struct.pack_into(">I", hdr, 16, offset + len(image))
    struct.pack_into(">I", hdr, 20, 1)  # ditto key: new
    struct.pack_into(">I", hdr, 24, 1664)  # generic header size
    struct.pack_into(">I", hdr, 28, 384)  # industry header size
    name = path.name.encode()[:99]
    hdr[36:36 + len(name)] = name
    hdr[160:160 + 23] = b"high-frequency-viewer  "
    struct.pack_into(">H", hdr, 768, 0)  # orientation: left to right, top to bottom
    struct.pack_into(">H", hdr, 770, 1)  # one image element
    struct.pack_into(">I", hdr, 772, w)
    struct.pack_into(">I", hdr, 776, h)
    e = 780  # image element 0
    struct.pack_into(">I", hdr, e + 0, 0)  # data sign: unsigned
    struct.pack_into(">I", hdr, e + 4, 0)
    struct.pack_into(">f", hdr, e + 8, 0.0)
    struct.pack_into(">I", hdr, e + 12, 1023)
    struct.pack_into(">f", hdr, e + 16, 2.048)
    hdr[e + 20] = 50  # descriptor: RGB
    hdr[e + 21] = 1  # transfer: printing density
    hdr[e + 22] = 1  # colorimetric: printing density
    hdr[e + 23] = 10  # bit depth
    struct.pack_into(">H", hdr, e + 24, 1)  # packing: method A (filled to 32-bit words)
    struct.pack_into(">H", hdr, e + 26, 0)  # encoding: none
    struct.pack_into(">I", hdr, e + 28, offset)
    path.write_bytes(bytes(hdr) + image)


def picture(w, h, frame, rng):
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    base = 0.35 + 0.25 * np.sin(x / w * 3.1) * np.cos(y / h * 2.3)
    disc = ((x - 0.62 * w) ** 2 + (y - 0.45 * h) ** 2) < (0.18 * h) ** 2
    base = base + 0.18 * disc
    bars = ((x // 64) % 2 == 0) & (y > 0.75 * h)
    base = base + 0.06 * bars
    rgb = np.stack([base * 1.05, base, base * 0.9], axis=-1)
    grain = rng.normal(0, 0.012, (h, w, 1)).astype(np.float32)
    return rgb + grain


def add_damage(rgb, w, h, rng, keep=()):
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    out = rgb.copy()
    specks = [(0.2, 0.3, 3, -0.25), (0.33, 0.62, 5, 0.3), (0.5, 0.2, 2, -0.3), (0.71, 0.33, 4, -0.2),
              (0.82, 0.7, 6, 0.25), (0.44, 0.81, 3, -0.3)]
    for i, (fx, fy, r, d) in enumerate(specks):
        if keep and i not in keep:
            continue
        m = np.exp(-(((x - fx * w) ** 2 + (y - fy * h) ** 2) / (2 * r * r)))[..., None]
        out += d * m
    if not keep:
        scratch = np.exp(-((x - 0.57 * w) ** 2) / (2 * 0.8 ** 2))[..., None]
        out += 0.12 * scratch
        stain = np.exp(-(((x - 0.3 * w) ** 2 + (y - 0.62 * h) ** 2) / (2 * (0.05 * w) ** 2)))[..., None]
        out += np.array([0.0, 0.03, 0.06]) * stain
    return out


def smear(rgb, w, h):
    """A soft repair: a patch replaced by a blurred copy (lost grain)."""
    out = rgb.copy()
    x0, y0, s = int(0.15 * w), int(0.22 * h), int(0.06 * w)
    patch = out[y0:y0 + s, x0:x0 + s]
    k = np.ones(9) / 9
    for axis in (0, 1):
        patch = np.apply_along_axis(lambda v: np.convolve(np.pad(v, 4, mode="edge"), k, "valid"), axis, patch)
    out[y0:y0 + s, x0:x0 + s] = patch
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--frames", type=int, default=5)
    ap.add_argument("--width", type=int, default=2048)
    ap.add_argument("--height", type=int, default=1080)
    ap.add_argument("--first", type=int, default=1001)
    a = ap.parse_args()
    out = pathlib.Path(a.out)
    for side in ("before", "after"):
        (out / side).mkdir(parents=True, exist_ok=True)
    for i in range(a.frames):
        rng = np.random.default_rng(1000 + i)
        clean = picture(a.width, a.height, i, rng)
        before = add_damage(clean, a.width, a.height, rng)
        after = smear(add_damage(clean, a.width, a.height, rng, keep=(1,)), a.width, a.height)
        n = a.first + i
        for side, img in (("before", before), ("after", after)):
            codes = np.clip(np.rint(img * 1023), 0, 1023).astype(np.uint16)
            write_dpx(out / side / f"hfv_test.{n:07d}.dpx", codes)
    print(out)


if __name__ == "__main__":
    main()
