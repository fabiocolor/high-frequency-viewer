"""The lens's GPU filter (windows/viewer/lens.cpp, macos/viewer/filter.mm) matches spec v1.

`HighFrequencyView --lens-selftest` runs the same two shader passes the
lens draws with, on a float picture instead of a screen capture. The golden
fixture must match within 1e-4 for every case, and a picture quantised to
8 bits (what a screen capture delivers) must give the spec view of those
8-bit values within 1e-4. Needs Direct3D 11 (hardware, or the software
device) or Metal; no window is opened and the screen is not read.
"""
import json
import os
import pathlib
import struct
import subprocess
import sys
import tempfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SPEC = ROOT / "spec"
sys.path.insert(0, str(SPEC))

import high_frequency_reference as ref  # noqa: E402

VIEWER = ROOT / "build" / {
    "win32": "windows/viewer/Release/HighFrequencyView.exe",
    "darwin": "macos/viewer/HighFrequencyView.app/Contents/MacOS/HighFrequencyView",
}.get(sys.platform, "linux/viewer/high-frequency-view")


@pytest.fixture(scope="module")
def viewer():
    if not VIEWER.exists():
        if os.environ.get("HF_REQUIRE_BUILD") == "1":
            pytest.fail("viewer not built")
        pytest.skip("viewer not built (cmake --build build --config Release)")
    return VIEWER


def run(viewer, tmp, rgb, w, h, sigma, gain):
    src, out = tmp / "in.f32", tmp / "out.f32"
    src.write_bytes(struct.pack(f"<{len(rgb)}f", *rgb))
    r = subprocess.run([str(viewer), "--lens-selftest", str(src), str(w), str(h), repr(sigma), repr(gain), str(out)],
                       capture_output=True, text=True, timeout=120)
    assert r.returncode == 0, r.stderr
    return list(struct.unpack(f"<{len(rgb)}f", out.read_bytes()))


def test_lens_filter_matches_golden(viewer):
    doc = json.loads((SPEC / "high_frequency_golden.json").read_text())
    with tempfile.TemporaryDirectory() as tmp:
        for case in doc["cases"]:
            out = run(viewer, pathlib.Path(tmp), doc["input"], doc["width"], doc["height"], case["sigma"], case["gain"])
            worst = max(abs(a - b) for a, b in zip(out, case["output"]))
            assert worst <= doc["tolerance"], (case["sigma"], case["gain"], worst)


def test_lens_filter_on_8_bit_screen_values(viewer):
    doc = json.loads((SPEC / "high_frequency_golden.json").read_text())
    screen = [round(min(1.0, max(0.0, v)) * 255) / 255 for v in doc["input"]]
    with tempfile.TemporaryDirectory() as tmp:
        out = run(viewer, pathlib.Path(tmp), screen, doc["width"], doc["height"], 6, 4)
    expected = ref.high_frequency(screen, doc["width"], doc["height"], 6, 4)
    assert max(abs(a - b) for a, b in zip(out, expected)) <= doc["tolerance"]
