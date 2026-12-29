"""Compare an app's rendered High frequency frame with spec v1 on the source frame.

    python tools/compare_render.py SOURCE.dpx RENDERED.dpx [--sigma 6] [--gain 4]

Prints the largest and mean absolute differences (after clamping the reference
to 0..1, as an integer file must) and the share of samples within 1e-4,
1/1023 and 1/255.
"""
import argparse
import json
import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from dpx_io import high_frequency, read_dpx  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("source")
    ap.add_argument("rendered")
    ap.add_argument("--sigma", type=float, default=6)
    ap.add_argument("--gain", type=float, default=4)
    a = ap.parse_args()
    src, out = read_dpx(a.source), read_dpx(a.rendered)
    if src.shape != out.shape:
        sys.exit(f"size differs: {src.shape} vs {out.shape}")
    ref = np.clip(high_frequency(src, a.sigma, a.gain), 0, 1)
    d = np.abs(out - ref)
    print(json.dumps({
        "max_abs": float(d.max()), "mean_abs": float(d.mean()),
        "within_1e-4": float((d <= 1e-4).mean()), "within_1_1023": float((d <= 1 / 1023).mean()),
        "within_1_255": float((d <= 1 / 255).mean()),
        "ref_identity_max_abs": float(np.abs(out - src).max()),
    }, indent=1))


if __name__ == "__main__":
    main()
