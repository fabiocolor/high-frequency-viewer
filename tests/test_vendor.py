"""Vendored engine and image IO are the exact pinned upstream files."""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools"))

from check_vendor import mismatches  # noqa: E402


def test_vendored_files_match_upstream():
    assert mismatches() == []
