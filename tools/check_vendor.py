"""Checks that third_party/ still holds the exact upstream files named in each UPSTREAM.json.

    python tools/check_vendor.py

Exit status 1 and a list of mismatches if a vendored file was edited.
"""
import hashlib
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent / "third_party"


def mismatches():
    bad = []
    for manifest in sorted(ROOT.glob("*/UPSTREAM.json")):
        doc = json.loads(manifest.read_text())
        files = doc["files"]
        items = files.items() if isinstance(files, dict) else ((f["path"], f["sha256"]) for f in files)
        for rel, digest in items:
            path = manifest.parent / rel
            actual = hashlib.sha256(path.read_bytes()).hexdigest() if path.exists() else "missing"
            if actual != digest:
                bad.append(f"{path.relative_to(ROOT.parent)}: {actual} != {digest}")
    return bad


if __name__ == "__main__":
    problems = mismatches()
    print("\n".join(problems) or "vendored files match their UPSTREAM.json")
    sys.exit(1 if problems else 0)
