"""The spec v1 reference reproduces the golden fixture within its tolerance.

Every implementation added to this repo gets a test against the same fixture.
"""
import json
import pathlib
import sys

SPEC = pathlib.Path(__file__).resolve().parent.parent / "spec"
sys.path.insert(0, str(SPEC))

import high_frequency_reference as ref  # noqa: E402


def test_reference_matches_golden():
    doc = json.loads((SPEC / "high_frequency_golden.json").read_text())
    assert doc["spec"] == "fabiocolor-high-frequency-view.v1"
    w, h, rgb = doc["width"], doc["height"], doc["input"]
    for case in doc["cases"]:
        out = ref.high_frequency(rgb, w, h, case["sigma"], case["gain"])
        assert len(out) == len(case["output"])
        worst = max(abs(a - b) for a, b in zip(out, case["output"]))
        assert worst <= doc["tolerance"], (case["sigma"], case["gain"], worst)
