"""The file viewer's read path (sequence finding, DPX/EXR reader, engine)
matches spec v1.

Runs the built hfview_probe, which uses the viewer's
own code: the golden fixture's picture as a float OpenEXR must give the
fixture's output within 1e-4, and a 10-bit DPX sequence must give the spec
reference of its code values (no LUT, no linearisation) within 1e-4.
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
sys.path.insert(0, str(ROOT / "tools"))

import high_frequency_reference as ref  # noqa: E402

PROBE = ROOT / "build" / ("windows/viewer/Release/hfview_probe.exe" if sys.platform == "win32" else "common/hfview_probe")


@pytest.fixture(scope="module")
def probe():
    if not PROBE.exists():
        if os.environ.get("HF_REQUIRE_BUILD") == "1":
            pytest.fail("viewer probe not built")
        pytest.skip("viewer probe not built (cmake --build build --config Release)")
    return PROBE


def write_exr_float(path, w, h, rgb):
    """Uncompressed scanline OpenEXR, 32-bit float R, G, B (rgb: row-major, top row first)."""
    def attr(name, typ, data):
        return name.encode() + b"\0" + typ.encode() + b"\0" + struct.pack("<i", len(data)) + data
    chlist = b"".join(c.encode() + b"\0" + struct.pack("<iBBBBii", 2, 0, 0, 0, 0, 1, 1) for c in "BGR") + b"\0"
    box = struct.pack("<iiii", 0, 0, w - 1, h - 1)
    header = (struct.pack("<ii", 20000630, 2) + attr("channels", "chlist", chlist)
              + attr("compression", "compression", b"\0") + attr("dataWindow", "box2i", box)
              + attr("displayWindow", "box2i", box) + attr("lineOrder", "lineOrder", b"\0")
              + attr("pixelAspectRatio", "float", struct.pack("<f", 1.0))
              + attr("screenWindowCenter", "v2f", struct.pack("<ff", 0, 0))
              + attr("screenWindowWidth", "float", struct.pack("<f", 1.0)) + b"\0")
    blocks = []
    for y in range(h):
        row = rgb[y * w * 3:(y + 1) * w * 3]
        data = b"".join(struct.pack(f"<{w}f", *row[c::3]) for c in (2, 1, 0))
        blocks.append(struct.pack("<ii", y, len(data)) + data)
    offsets, pos = [], len(header) + 8 * h
    for b in blocks:
        offsets.append(pos)
        pos += len(b)
    path.write_bytes(header + struct.pack(f"<{h}Q", *offsets) + b"".join(blocks))


def run(probe, target, sigma, gain, out):
    r = subprocess.run([str(probe), str(target), repr(sigma), repr(gain), str(out)], capture_output=True, text=True,
                       timeout=120)
    assert r.returncode == 0, r.stderr
    info = dict(kv.split("=", 1) for kv in r.stdout.split())
    n = int(info["width"]) * int(info["height"]) * 3
    values = list(struct.unpack(f"<{n}f", out.read_bytes()))
    return info, values


def test_float_exr_matches_golden(probe):
    doc = json.loads((SPEC / "high_frequency_golden.json").read_text())
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        exr = tmp / "golden.0001.exr"
        write_exr_float(exr, doc["width"], doc["height"], doc["input"])
        for case in doc["cases"]:
            info, out = run(probe, exr, case["sigma"], case["gain"], tmp / "out.f32")
            assert (int(info["width"]), int(info["height"])) == (doc["width"], doc["height"])
            worst = max(abs(a - b) for a, b in zip(out, case["output"]))
            assert worst <= doc["tolerance"], (case["sigma"], case["gain"], worst)


def test_dpx_sequence_code_values(probe):
    np = pytest.importorskip("numpy")
    from make_test_frames import write_dpx
    rng = np.random.default_rng(7)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        frames = []
        for n in (1001, 1002, 1003):
            codes = rng.integers(0, 1024, size=(23, 37, 3), dtype=np.uint16)
            write_dpx(tmp / f"shot_v1.{n:07d}.dpx", codes)
            frames.append(codes)
        (tmp / "notes.txt").write_text("not a frame")
        info, _ = run(probe, tmp, 6, 4, tmp / "out.f32")
        assert (info["frames"], info["start"], info["first"]) == ("3", "0", "shot_v1.0001001.dpx")
        info, out = run(probe, tmp / "shot_v1.0001002.dpx", 2.5, 4, tmp / "out.f32")
        assert info["start"] == "1"
        x = (frames[1].astype(np.float64) / 1023.0).ravel().tolist()
        expected = ref.high_frequency(x, 37, 23, 2.5, 4)
        assert max(abs(a - b) for a, b in zip(out, expected)) <= 1e-4


def test_dustbuster_project_paths(probe):
    """--follow-dustbuster: the window title names the project and the sides on
    screen; the project's inputsequences table (DustBuster+ 15 schema, as in a
    project opened from a sequence) names the source and result sequences."""
    if sys.platform != "win32":
        pytest.skip("DustBuster+ and its companion pane are Windows only")
    import sqlite3
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        mmd = tmp / "shot" / "before.mmd"
        mmd.mkdir(parents=True)
        m2d = mmd / "hfv_test.[0001001-0001005].dpx.m2d"
        db = sqlite3.connect(m2d)
        db.execute("CREATE TABLE inputsequences ( id INTEGER PRIMARY KEY AUTOINCREMENT , type TEXT , url TEXT , "
                   "sequenceDescription TEXT )")
        db.executemany("INSERT INTO inputsequences (type, url, sequenceDescription) VALUES (?, ?, ?)", [
            ("file sequence", "original/hfv_test.#######.dpx[0001001-0001005]",
             "base=IS2|endframe=1005|role=input|startframe=1001|width=2048"),
            ("file sequence", "../before/hfv_test.#######.dpx[0001001-0001005]",
             "endframe=1005|role=output|startframe=1001|width=2048"),
        ])
        db.commit()
        db.close()
        title = (f"DIAMANT-Film DustBuster+ V15.0.37 - [DESTRUCTIVE] - <{m2d}> Source|Output")
        r = subprocess.run([str(probe), "--dustbuster", title, "1003"], capture_output=True, text=True, timeout=60)
        assert r.returncode == 0, r.stderr
        info = dict(line.split("=", 1) for line in r.stdout.splitlines())
        assert info["sides"] == "Source|Output"
        assert info["range"] == "1001-1005"
        assert pathlib.Path(info["input"]) == (mmd / "original" / "hfv_test.0001003.dpx").resolve()
        assert pathlib.Path(info["output"]) == (tmp / "shot" / "before" / "hfv_test.0001003.dpx").resolve()
        r = subprocess.run([str(probe), "--dustbuster", "Untitled - Notepad", "1003"], capture_output=True,
                           text=True, timeout=60)
        assert r.returncode == 1
