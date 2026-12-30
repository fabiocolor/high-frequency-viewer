"""Checks for installers/linux/install.sh linker and missing-library reporting."""
import os
import pathlib
import shutil
import stat
import subprocess
import sys
import tempfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parent.parent
INSTALL_SH = ROOT / "installers" / "linux" / "install.sh"
DESKTOP = ROOT / "linux" / "viewer" / "high-frequency-view.desktop"


def run_install(ldd_script, *args):
    if sys.platform != "linux":
        pytest.skip("Linux installer only")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        pkg = tmp / "pkg"
        home = tmp / "home"
        fake_bin = tmp / "bin"
        pkg.mkdir()
        home.mkdir()
        fake_bin.mkdir()

        shutil.copy2(INSTALL_SH, pkg / "install.sh")
        shutil.copy2(DESKTOP, pkg / "high-frequency-view.desktop")
        exe = pkg / "high-frequency-view"
        exe.write_text("#!/bin/sh\nexit 0\n")
        exe.chmod(exe.stat().st_mode | stat.S_IXUSR)

        fake_ldd = fake_bin / "ldd"
        fake_ldd.write_text(ldd_script)
        fake_ldd.chmod(fake_ldd.stat().st_mode | stat.S_IXUSR)

        env = os.environ.copy()
        env["HOME"] = str(home)
        env["PATH"] = f"{fake_bin}:{env.get('PATH', '')}"
        env.pop("XDG_DATA_HOME", None)
        env.pop("XDG_CONFIG_HOME", None)

        res = subprocess.run(
            ["/bin/sh", str(pkg / "install.sh"), *args],
            cwd=pkg,
            env=env,
            capture_output=True,
            text=True,
            timeout=30,
        )
        return res, home


def test_missing_shared_library_shows_guidance():
    ldd_script = """#!/bin/sh
cat <<'EOF'
\tlinux-vdso.so.1 (0x00007fff00000000)
\tlibgtk-3.so.0 => /lib64/libgtk-3.so.0 (0x00007f0000100000)
\tlibXcomposite.so.1 => not found
\tlibXdamage.so.1 => not found
\tlibc.so.6 => /lib64/libc.so.6 (0x00007f0000000000)
EOF
exit 0
"""
    res, home = run_install(ldd_script)
    out = res.stdout + res.stderr
    assert res.returncode == 1
    assert "Missing libraries (install GTK 3, libXcomposite and libXdamage" in out
    assert "libXcomposite.so.1 => not found" in out
    assert "libXdamage.so.1 => not found" in out
    assert "dynamic linker error" not in out
    assert not (home / ".local" / "bin" / "high-frequency-view").exists()


def test_version_mismatch_shows_linker_error():
    ldd_script = """#!/bin/sh
cat <<'EOF'
./high-frequency-view: /lib64/libc.so.6: version `GLIBC_2.34' not found (required by ./high-frequency-view)
./high-frequency-view: /lib64/libstdc++.so.6: version `GLIBCXX_3.4.29' not found (required by ./high-frequency-view)
\tlinux-vdso.so.1 (0x00007fff00000000)
\tlibgtk-3.so.0 => /lib64/libgtk-3.so.0 (0x00007f0000100000)
\tlibc.so.6 => /lib64/libc.so.6 (0x00007f0000000000)
EOF
exit 1
"""
    res, home = run_install(ldd_script)
    out = res.stdout + res.stderr
    assert res.returncode == 1
    assert "dynamic linker error" in out
    assert "GLIBC_2.34" in out
    assert "GLIBCXX_3.4.29" in out
    assert "Missing libraries" not in out
    assert not (home / ".local" / "bin" / "high-frequency-view").exists()


def test_clean_ldd_installs_and_removes():
    if sys.platform != "linux":
        pytest.skip("Linux installer only")
    ldd_script = """#!/bin/sh
cat <<'EOF'
\tlinux-vdso.so.1 (0x00007fff00000000)
\tlibgtk-3.so.0 => /lib64/libgtk-3.so.0 (0x00007f0000100000)
\tlibc.so.6 => /lib64/libc.so.6 (0x00007f0000000000)
EOF
exit 0
"""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        pkg, home, fake_bin = tmp / "pkg", tmp / "home", tmp / "bin"
        pkg.mkdir()
        home.mkdir()
        fake_bin.mkdir()
        shutil.copy2(INSTALL_SH, pkg / "install.sh")
        shutil.copy2(DESKTOP, pkg / "high-frequency-view.desktop")
        exe = pkg / "high-frequency-view"
        exe.write_text("#!/bin/sh\nexit 0\n")
        exe.chmod(exe.stat().st_mode | stat.S_IXUSR)
        fake_ldd = fake_bin / "ldd"
        fake_ldd.write_text(ldd_script)
        fake_ldd.chmod(fake_ldd.stat().st_mode | stat.S_IXUSR)
        env = os.environ.copy()
        env["HOME"] = str(home)
        env["PATH"] = f"{fake_bin}:{env.get('PATH', '')}"
        env.pop("XDG_DATA_HOME", None)
        env.pop("XDG_CONFIG_HOME", None)
        res = subprocess.run(["/bin/sh", str(pkg / "install.sh")], cwd=pkg, env=env, capture_output=True, text=True, timeout=30)
        assert res.returncode == 0, res.stdout + res.stderr
        assert (home / ".local" / "bin" / "high-frequency-view").exists()
        assert (home / ".local" / "share" / "applications" / "high-frequency-view.desktop").exists()
        rm = subprocess.run(["/bin/sh", str(pkg / "install.sh"), "--remove"], cwd=pkg, env=env, capture_output=True, text=True, timeout=30)
        assert rm.returncode == 0, rm.stdout + rm.stderr
        assert not (home / ".local" / "bin" / "high-frequency-view").exists()
        assert not (home / ".local" / "share" / "applications" / "high-frequency-view.desktop").exists()
