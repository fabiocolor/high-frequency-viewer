# High Frequency Viewer

A free, open-source quality control (QC) view for film restoration. It shows
dust, scratches, stains and smeared repairs on an even grey, on top of the
viewer already in use: DaVinci Resolve, DustBuster+ / DIAMANT, Phoenix, Nuke,
Natron or a video player. For Windows, macOS and Linux.

It is display only. It does not change the project, the media or the render.

![The same shot in the normal picture and in the High frequency view](docs/normal-and-high-frequency.jpg)

*Left: normal picture. Right: High frequency view. Footage: Prelinger
Archives, archive.org.*

**[Download version 1.1.1](https://github.com/fabiocolor/high-frequency-viewer/releases/latest)**
· [Watch the video (67 s, no sound)](https://github.com/fabiocolor/high-frequency-viewer/releases/download/v1.1.1/HighFrequencyView-1.1.1-showcase.mp4)

| System | Package | On and off |
| --- | --- | --- |
| Windows x64 | `HighFrequencyView-Setup-1.1.1.exe` | `Ctrl+Alt+Shift+H` |
| macOS 14 or later | `HighFrequencyView-1.1.1.dmg` | `Command+Option+Shift+H` |
| Linux x86-64 (X11) | `HighFrequencyView-1.1.1-linux-x86_64.tar.gz` | `Ctrl+Alt+Shift+H` |

## Why use it

When a shot plays, the eye follows faces, movement and light. Dust, hairs, fine
scratches and faint stains are small and low in contrast, so they are easy to
miss. A repair that left a soft patch behind is easy to miss too.

The High frequency view removes the large areas of tone and colour and leaves
the fine detail on mid grey, at the same strength in dark and bright parts of
the shot. It helps to answer two questions:

1. **What is still there?** Dirt, dust, hairs, scratches and stains that were
   missed.
2. **Did the repair hurt the picture?** Film grain gives the grey an even
   texture. A smeared, blurred or badly cloned repair shows as a smooth or
   mismatched patch.

The view has one [written definition](spec/High_Frequency_View_Spec.md) and
fixed defaults, so everyone checking a shot can look at the same thing.

### Suggested QC pass

1. Open the restored shot next to its source, in split screen or side by side
   where the program has it.
2. Switch the view on with the defaults. Raise sigma to look for stains and
   soft smears. Lower it for dust and grain.
3. Step through the frames. Look for specks, lines and hairs, then for patches
   where the grain is missing.
4. Repair with the view on. The result shows at once.
5. Switch the view off and play the shot at normal speed. The normal picture
   decides.

### Limits

- It gives no score and no pass or fail. Edges, textures and grain show up as
  well, so a person still decides what is damage and what belongs to the scene.
- It does not show flicker, unsteadiness, colour shifts or very large soft
  stains. Check those in the normal picture, in motion.
- The overlay works on the 8-bit picture on screen, after the program's zoom
  and viewing LUT. At gain 4, one 8-bit step is about 1.6% of the display
  range, so a very faint stain in a 10-bit scan can be lost. For the full
  values of the file, use the built-in DPX/EXR viewer.

## Install

The packages are not code-signed yet, so Windows and macOS may warn or block
the first start.

**Windows.** Run the installer. It needs no administrator rights (use
`/ALLUSERS` to install for everyone). Starting at sign-in and the Explorer
right-click entry for DPX and EXR files are optional. Uninstall from
Settings > Apps.

**macOS.** Open the disk image and drag the app to Applications. macOS blocks
the first start: allow it under System Settings > Privacy & Security. The app
asks once for the Screen Recording permission, which it needs to see the
viewer. If it is missing from the list, add it there with **+** and open the
app again. It appears in the menu bar as **HF**.

**Linux.** Unpack the archive and run `./install.sh`. It installs for the
current user, and `./install.sh --remove` takes it away. GTK 3, libXcomposite
and libXdamage are required. `high-frequency-view --toggle` switches the view
from a desktop shortcut. On Wayland sessions, XWayland is required and the
overlay covers applications running through XWayland (such as DaVinci Resolve,
Nuke and Natron).

## Use

Start **High frequency view**. A small **HF** button floats on the screen.

- **Switch the view on or off:** click the HF button, or point at a viewer and
  press the hotkey.
- **Move the button:** drag it.
- **Open the menu:** right-click the button to pick another viewer, change
  sigma and gain, open the file viewer or hide the button.

Clicks, pen strokes and menus pass through to the program underneath, so it is
possible to paint, compare and scrub with the view on. In split screen, wipe
and side by side, both sides show the view, including repairs that are not
rendered yet.

| Control | Default | Keys, with `Ctrl+Alt+Shift` (on a Mac `Command+Option+Shift`) |
| --- | --- | --- |
| On and off | | `H` |
| Sigma: low for grain and dust, high for stains and soft smears | 6 | `[` and `]` |
| Gain: how strongly the detail stands out | 4 | `-` and `=` |
| Back to the defaults | | `0` |

On Windows the viewer is found automatically. On macOS that needs the
Accessibility permission. Without it, drag a box round the picture once per
program, and draw it again if the panels change size. Linux finds the viewer
where the program gives it its own window, and otherwise uses the same box.

### DPX/EXR file viewer

The built-in viewer filters the values in the file (10, 16 or 32 bit) instead
of the picture on screen. Open it from the HF menu, or on Windows by
right-clicking a DPX file, an EXR file or a sequence folder in Explorer. It
can also compare two sequences.

## Checked programs

| Program | System | Checked |
| --- | --- | --- |
| DaVinci Resolve Studio 21 | Windows, macOS | Playback, menus and hotkeys. Repairs with the view on (Windows) |
| DustBuster+ / DIAMANT 15.0.37 | Windows | Attached and detached viewer, split screen, side by side, repairs before rendering |
| Phoenix 2025.4 | Windows | Single and split compare, menus, repairs |
| Nuke 17 | Windows, macOS | Viewer controls, zoom and menus. Playback and repairs (Windows) |
| Natron 2.5.0 | Windows, Linux | Zoom and menus. Wipe compare and repairs (Windows) |
| VLC | Windows | Playback |

Other video players should work the same way but have not been checked. Not
tested: Intel Macs, finding the viewer automatically on macOS, Resolve and Nuke
on Linux, and Wayland desktops.

## Build and test

Windows, with Visual Studio 2022 Build Tools, CMake, Python with pytest and
numpy, and Inno Setup 6:

    installers\win\build.ps1

macOS, with Xcode, CMake, and Python with pytest and numpy:

    installers/mac/build.sh

Linux, with Docker or Podman:

    installers/linux/build.sh

Each script builds the program, runs the tests and makes the package. The tests
compare every version of the filter with the reference in `spec/`.

| Folder | Contents |
| --- | --- |
| `spec/` | Definition of the view, Python reference and test values |
| `windows/`, `macos/`, `linux/` | The overlay and file viewer for each system |
| `common/` | Frame reading for the macOS and Linux file viewers |
| `installers/` | Package scripts |
| `tests/`, `tools/` | Tests and helper scripts |
| `third_party/` | Filter and DPX/EXR reader from [Advanced Dirt Removal](https://github.com/fabiocolor/Advanced-Dirt-Removal) (MIT) |

What changed in each version: [CHANGELOG.md](CHANGELOG.md).

## Licence

[MIT](LICENSE). Copyright Fabio Bedoya (Fabiocolor).

DaVinci Resolve, DIAMANT, DustBuster+, Phoenix, Nuke, Natron and VLC belong to
their owners. This project is independent and is not affiliated with them.
