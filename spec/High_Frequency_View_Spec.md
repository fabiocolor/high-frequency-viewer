# High frequency view (spec v1)

One definition of the **High frequency** view for every tool that shows it, so
the picture and the controls are the same everywhere.

It is an inspection aid for finding dirt, dust, scratches, stains and other
film damage, and for checking repairs. Flat areas are mid grey. Specks,
scratches, smears, stains and soft or smeared repairs stand out. It is display
only: it never changes the media, a repair or a render.

## Definition

Per channel (R, G, B independently):

    out = 0.5 + (x - G_sigma(x)) * gain

- `x` is the picture's code values as the tool receives them, normalised to
  0..1: no linearisation and no viewing LUT before the filter. In a
  file viewer that is the file's own values. In a screen overlay it is the
  8-bit picture on screen, after the program's zoom and viewing LUT.
- `G_sigma` is a separable Gaussian: weights `exp(-t^2 / (2 sigma^2))` for
  `|t| <= r`, `r = max(1, ceil(3 sigma))`, normalised to sum 1, applied
  horizontally then vertically, with edges clamped (the edge pixel repeats).
- The result is not linearised or graded afterwards, and no viewing LUT is
  applied to it. Displays clamp it to 0..1. Alpha is opaque.

## Controls

| Control | Default | Range | Meaning |
| --- | --- | --- | --- |
| High frequency sigma (px) | 6 | 0.5 to 50 | Blur size in **full-resolution source pixels**. Smaller shows only the finest detail (grain, dust); larger also shows stains and soft smears. |
| High frequency gain | 4 | 0 to 20 | Amplification of the detail around mid grey. |

When a tool shows a reduced-resolution picture (a proxy or a preview
render) and knows the scale, it scales sigma by displayed width / full width
so the view keeps the same meaning.

## Where it is used

- **High Frequency Viewer** (this repository): the screen overlay and the
  DPX/EXR file viewer.
- **[Advanced Dirt Removal](https://github.com/fabiocolor/Advanced-Dirt-Removal)**:
  the **High frequency** view in the OFX plugin, `--view high_frequency` on
  `adr clean`, and `adr high-frequency` to render the view of existing frames.

## Conformance

`high_frequency_reference.py` in this folder is the reference (pure Python,
float64). It writes `high_frequency_golden.json`: a 17x11 test picture and the
expected unclamped output for five sigma/gain pairs. Every implementation
carries a copy of that file in its tests and must match within 1e-4. Change
the definition only here, bump the version, regenerate the fixture and update
every implementation together.
