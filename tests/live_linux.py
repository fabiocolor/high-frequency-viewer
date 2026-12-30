"""Live check of the Linux lens on a private virtual X display (not part of pytest).

    python3 tests/live_linux.py [output-folder]     (HF_EXE=... for another copy of the program)

Needs Xvfb, openbox, ffmpeg/ffplay and xdotool. Shows a picture in a real program window,
switches the view on with the hotkey, and compares the screen with the spec reference:
position, values, following a move, a window in front, click-through, menus and switching off.
"""
import os
import pathlib
import subprocess
import sys
import tempfile
import time

import numpy as np

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = pathlib.Path(os.environ.get("HF_EXE", ROOT / "build" / "linux" / "viewer" / "high-frequency-view"))
W, H = 1280, 800
DISPLAY = f":{os.getpid() % 500 + 90}"
out = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp())
out.mkdir(parents=True, exist_ok=True)
home = tempfile.TemporaryDirectory()
env = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS")}
env.update(DISPLAY=DISPLAY, XDG_CONFIG_HOME=home.name, SDL_VIDEODRIVER="x11", GDK_BACKEND="x11", LIBGL_ALWAYS_SOFTWARE="1",
           XDG_SESSION_TYPE="x11", __EGL_VENDOR_LIBRARY_FILENAMES="/usr/share/glvnd/egl_vendor.d/50_mesa.json")
procs, failed = [], []


def spawn(*cmd):
    log = open(out / f"{pathlib.Path(cmd[0]).name}.log", "ab")
    procs.append(subprocess.Popen([str(c) for c in cmd], env=env, stdout=log, stderr=log))
    return procs[-1]


def xdo(*a):
    return subprocess.run(["xdotool", *map(str, a)], env=env, capture_output=True, text=True).stdout.strip()


def screen(name=None):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-f", "x11grab", "-draw_mouse", "0", "-video_size", f"{W}x{H}", "-i", DISPLAY,
                          "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], env=env, capture_output=True).stdout
    a = np.frombuffer(raw, np.uint8).reshape(H, W, 3)
    if name:
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-i", "-", str(out / f"{name}.png")],
                       input=raw, check=True)
    return a.astype(np.float64) / 255


def view(x, sigma=6.0, gain=4.0):
    r = max(1, int(np.ceil(3 * sigma)))
    k = np.exp(-np.arange(-r, r + 1) ** 2 / (2 * sigma ** 2))
    k /= k.sum()
    for axis in (1, 0):
        pad = [(0, 0)] * 3
        pad[axis] = (r, r)
        p = np.pad(x if axis else y1, pad, "edge")
        n = x.shape[axis]
        y1 = sum(w * np.take(p, np.arange(n) + i, axis) for i, w in enumerate(k))
    return np.clip(0.5 + (x - y1) * gain, 0, 1)


def check(name, ok, note=""):
    print(("PASS " if ok else "FAIL ") + name + (f"  {note}" if note else ""), flush=True)
    if not ok:
        failed.append(name)


def hotkey():
    xdo("key", "ctrl+alt+shift+h")
    time.sleep(0.7)


def window(title):
    return xdo("search", "--onlyvisible", "--name", title).split("\n")[-1]


def place(w):
    g = dict(l.split("=") for l in xdo("getwindowgeometry", "--shell", w).split("\n"))
    return int(g["X"]), int(g["Y"]), int(g["WIDTH"]), int(g["HEIGHT"])


def main():
    spawn("Xvfb", DISPLAY, "-screen", "0", f"{W}x{H}x24", "-nolisten", "tcp")
    time.sleep(1)
    spawn("openbox")
    # A picture with gradients, detail, specks and a scratch.
    rng = np.random.default_rng(3)
    yy, xx = np.mgrid[0:480, 0:640]
    img = np.stack([90 + 60 * np.sin(xx / 90 + c) + 40 * np.cos(yy / 70) for c in range(3)], 2) + rng.normal(0, 3, (480, 640, 1))
    for _ in range(40):
        y, x = rng.integers(5, 470), rng.integers(5, 630)
        img[y:y + 3, x:x + 4] = rng.choice([20, 235])
    img[:, 333] += 30
    ppm = out / "picture.ppm"
    ppm.write_bytes(b"P6 640 480 255\n" + np.clip(img, 0, 255).astype(np.uint8).tobytes())
    host = spawn("ffplay", "-v", "error", "-loop", "0", "-window_title", "host", "-x", "640", "-y", "480", ppm)
    lens = spawn("dbus-run-session", EXE)
    time.sleep(2.5)
    w = window("^host$")
    xdo("windowmove", w, 300, 150)
    xdo("windowactivate", w)
    time.sleep(0.5)
    x, y, ww, hh = place(w)
    crop = lambda s: s[y:y + hh, x:x + ww]
    # ffplay has no viewer window of its own, so a box is asked for once and remembered.
    xdo("mousemove", x + 300, y + 200)
    plain = screen("1-plain")
    hotkey()
    screen("2-asks-for-a-box")
    bx, by, bw, bh = 40, 30, 560, 400
    xdo("mousemove", x + bx, y + by, "mousedown", 1)
    for i in range(1, 11):
        xdo("mousemove", x + bx + bw * i // 10, y + by + bh * i // 10)
    xdo("mouseup", 1)
    time.sleep(2.6)  # the label goes away after 1.8 s
    on = screen("3-on")
    region = lambda s, dx=0, dy=0: s[y + dy + by:y + dy + by + bh, x + dx + bx:x + dx + bx + bw]
    original = region(plain)
    expected = view(original)
    err = np.abs(region(on) - expected)
    check("view matches the spec on screen", err.max() <= 1.01 / 255, f"largest difference {err.max() * 255:.2f} of 255")
    outside = np.abs(on - plain)
    outside[y + by:y + by + bh, x + bx:x + bx + bw] = 0
    outside[76:104, 16:84] = 0  # the HF button, which turns green
    check("nothing else on screen changes", outside.max() == 0)
    xdo("mousemove", x + 300, y + 200, "click", 2)  # a double left click is full screen in ffplay
    under = xdo("getmouselocation", "--shell")
    check("the pointer reaches the program through the view", f"WINDOW={w}" in under or xdo("getactivewindow") == w, under.replace("\n", " "))
    xdo("key", "ctrl+alt+shift+equal")
    time.sleep(2.4)
    err = np.abs(region(screen("4-gain-5")) - view(original, 6, 5))
    check("gain hotkey", err.max() <= 1.01 / 255, f"{err.max() * 255:.2f}")
    xdo("key", "ctrl+alt+shift+0")
    xdo("windowmove", w, 380, 210)
    time.sleep(2.4)
    x2, y2, _, _ = place(w)
    err = np.abs(region(screen("5-moved"), x2 - x, y2 - y) - expected)
    check("follows a moved window", err.max() <= 1.01 / 255, f"{err.max() * 255:.2f}")
    # Another program in front of the viewer stays visible.
    spawn("ffplay", "-v", "error", "-f", "lavfi", "-window_title", "front", "-x", "300", "-y", "200", "-i", "color=c=0xC02020:s=300x200")
    time.sleep(1.5)
    f = window("^front$")
    xdo("windowmove", f, x2 + 150, y2 + 120)
    xdo("windowactivate", f)
    time.sleep(1)
    shot = screen("6-window-in-front") * 255
    red = (shot[..., 0] > 170) & (shot[..., 1:] < 60).all(2)
    check("a window in front stays visible", red.sum() == 300 * 200, f"{red.sum()} of 60000 pixels")
    xdo("windowclose", f)
    xdo("windowactivate", w)
    time.sleep(0.5)
    hotkey()
    x, y = x2, y2
    check("switches off cleanly", np.abs(region(screen("7-off")) - original).max() == 0)
    hotkey()  # the box is remembered: no question this time
    time.sleep(2)
    err = np.abs(region(screen("8-on-again")) - expected)
    check("on again without asking", err.max() <= 1.01 / 255, f"{err.max() * 255:.2f}")
    # The floating button: right-click menu, then left click to switch off.
    # Dismiss the menu by clicking empty desktop rather than Escape: on older SDL2 (e.g. Rocky 8),
    # XUngrabKeyboard while Escape is still held delivers KeymapNotify to ffplay and quits it.
    xdo("mousemove", 50, 90, "click", 3)
    time.sleep(0.6)
    screen("9-menu")
    xdo("mousemove", 5, 5, "click", 1)
    time.sleep(0.4)
    xdo("mousemove", 50, 90, "click", 1)
    time.sleep(0.8)
    check("the button switches the view off", np.abs(region(screen("10-button-off")) - expected).max() > 0.2)
    xdo("click", 1)
    time.sleep(2.4)
    check("the button switches it on", np.abs(region(screen()) - expected).max() <= 1.01 / 255)
    host.terminate()
    time.sleep(1)
    check("still running after the program closes", lens.poll() is None)


try:
    main()
finally:
    for p in reversed(procs):
        p.terminate()
print(f"{len(failed)} failed; pictures in {out}")
sys.exit(bool(failed))
