"""Read 8/10/16-bit RGB DPX frames as float code values 0..1 (numpy), for checks."""
import struct

import numpy as np


def read_dpx(path):
    data = open(path, "rb").read()
    magic = data[:4]
    if magic == b"SDPX":
        e = ">"
    elif magic == b"XPDS":
        e = "<"
    else:
        raise ValueError(f"{path}: not a DPX file")
    offset = struct.unpack_from(e + "I", data, 4)[0]
    w, h = struct.unpack_from(e + "II", data, 772)
    descriptor, bits = data[800], data[803]
    packing = struct.unpack_from(e + "H", data, 804)[0]
    if descriptor not in (50, 51):
        raise ValueError(f"{path}: descriptor {descriptor} is not RGB/RGBA")
    ch = 3 if descriptor == 50 else 4
    if bits == 10 and ch == 3:
        words = np.frombuffer(data, dtype=e + "u4", count=w * h, offset=offset).astype(np.uint32)
        shift = (22, 12, 2) if packing == 1 else (20, 10, 0)
        rgb = np.stack([(words >> s) & 1023 for s in shift], axis=-1).reshape(h, w, 3)
        return rgb.astype(np.float64) / 1023.0
    if bits == 16:
        v = np.frombuffer(data, dtype=e + "u2", count=w * h * ch, offset=offset).reshape(h, w, ch)
        return v[..., :3].astype(np.float64) / 65535.0
    if bits == 8:
        v = np.frombuffer(data, dtype=np.uint8, count=w * h * ch, offset=offset).reshape(h, w, ch)
        return v[..., :3].astype(np.float64) / 255.0
    raise ValueError(f"{path}: {bits}-bit {ch}-channel DPX is not supported here")


def high_frequency(rgb, sigma, gain):
    """Spec v1 in numpy float64 (same as spec/high_frequency_reference.py)."""
    r = max(1, int(np.ceil(3 * sigma)))
    t = np.arange(-r, r + 1)
    k = np.exp(-t * t / (2 * sigma * sigma))
    k /= k.sum()
    h, w, _ = rgb.shape
    xs = np.clip(np.arange(w)[:, None] + t[None, :], 0, w - 1)
    blur = np.einsum("yxkc,k->yxc", rgb[:, xs, :], k)
    ys = np.clip(np.arange(h)[:, None] + t[None, :], 0, h - 1)
    blur = np.einsum("ykxc,k->yxc", blur[ys, :, :], k)
    return 0.5 + (rgb - blur) * gain
