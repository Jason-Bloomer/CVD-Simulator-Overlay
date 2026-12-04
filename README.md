# CVD Simulator Overlay

A live, click-through, always-on-top overlay for Windows. It shows any running
window (a game, Photoshop, a UI mockup, a web page) as people with colour vision
deficiencies see it, in real time. You keep working in the app underneath.

Windows' built-in *Color filters* (Settings → Accessibility) are corrective
filters. They are meant to help colour-blind users tell colours apart. They do
not show a person with normal vision what a colour-blind person sees. This tool
does the opposite job: it **simulates**, using the peer-reviewed models from the
vision-science literature, computed in linear light on the GPU.

![simulation chart](docs/simulation_chart.png)

*Rows: a fully saturated hue sweep (top half) and a darker, less saturated sweep
(bottom half), passed through each simulation by the exact pipeline the GPU runs.*

---

## Quick start

1. Run `dist/CVDSimOverlay.exe`. There is no installer and nothing else is needed.
   - Requires **Windows 10 version 2004 (build 19041) or newer**, or Windows 11.
   - Requires any Direct3D 10-class GPU or better.
   - The exe uses only DLLs that ship with Windows. That includes
     `d3dcompiler_47.dll`, which compiles the shaders at start-up in about 50 ms.
2. The whole primary monitor turns into the simulation. The default is
   **deuteranopia**, the most common severe type.
3. Use the tray icon or the global hotkeys below. Press **Ctrl+Alt+Shift+F1** to
   show the hotkey list on screen.

The overlay never takes focus and passes every click through. Your game or app
keeps the keyboard and mouse.

## Hotkeys

All hotkeys are **Ctrl+Alt+Shift + key**. The modifier can be changed in the
settings file. Ctrl+Alt alone is avoided on purpose: it equals AltGr on many
keyboard layouts, so it would steal characters such as `@`, `€` or `ć`.

| Key | Action |
|---|---|
| **C** / **Z** | next / previous simulation |
| **0 … 8** | jump to: 0 Normal · 1 Protanopia · 2 Deuteranopia · 3 Tritanopia · 4 Achromatopsia · 5 Protanomaly · 6 Deuteranomaly · 7 Tritanomaly · 8 Blue-cone monochromacy |
| **V** | cycle the view (see below) |
| **,** / **.** | move the wipe divider |
| **D** | wipe divider follows the mouse |
| **PgUp** / **PgDn** | anomalous-trichromacy severity ±10 % |
| **B** | dichromacy model: Brettel 1997 → Viénot 1999 → Machado 2009 |
| **P** | save the *simulated* screen as a PNG to `Pictures\CVD Simulator` |
| **H** | hide / show (pause). While hidden, the GPU and capture resources are released. |
| **M** | move to the next monitor |
| **L** | labels on / off |
| **F1** | hotkey help |
| **Q** | quit |

The tray menu also exposes all of these. It adds the display transfer function,
monitor selection, and links to the screenshot folder and the settings file.

Use **P** for screenshots. PrintScreen and the Snipping Tool do not capture the
overlay, by design (see "How it works").

## Views

| View | What you see | Good for |
|---|---|---|
| **Full screen** | the whole monitor simulated | playing or working "as" a CVD user |
| **Wipe** | left of the divider is original, right is simulated, on the same pixels. The divider can follow the mouse. | sweeping across a health bar, legend or map |
| **Side by side** | left half live (original), right half is a simulated clone of the left half | put your app on the left half and interact with it while watching the result |
| **Quad, clone** | top-left quadrant live; the other quadrants show it as protanopia, deuteranopia and tritanopia | checking a dialog or HUD against all three dichromacies at once |
| **Quad, 50 %** | the whole screen at half size, four times: original, protan, deutan, tritan | checking a full-screen game scene at a glance. Downscaling is a 2×2 box filter **in linear light**. |

The quad views use whichever dichromacy model is currently selected.

## Simulations

| Mode | Physiology | Model used | Prevalence (approx.) |
|---|---|---|---|
| Protanopia | L cones absent | Brettel 1997 (default), Viénot 1999, or Machado 2009 | ≈1 % of males |
| Deuteranopia | M cones absent | same as above | ≈1 % of males |
| Tritanopia | S cones absent | Brettel 1997 (Viénot 1999 does not cover tritans, so Brettel is used) | < 1 in 10 000 |
| Protanomaly | L-pigment peak shifted toward M | Machado 2009, severity 0–100 % | ≈1 % of males |
| Deuteranomaly | M-pigment peak shifted toward L | Machado 2009, severity 0–100 % | ≈5 % of males, the most common CVD |
| Tritanomaly | S-pigment altered | Machado 2009 (approximate, see notes) | rare |
| Achromatopsia | **rod monochromacy**: no functioning cones | CIE 1951 scotopic V′(λ) | ≈1 in 30 000 |
| Blue-cone monochromacy | only S cones (plus rods) | Smith & Pokorny S-cone fundamental | ≈1 in 100 000 |

Red-green deficiency overall affects about 8 % of men and 0.4 % of women of
European ancestry, and 4–6.5 % of men of Chinese and Japanese ancestry (Birch 2012).

---

## How it works

```
 desktop ──► DXGI Desktop Duplication ──► GPU texture ──► pixel shader ──► DirectComposition
 (under the overlay)   (only when it changes)            (one full-screen pass)   swap chain on a
                                                                                  click-through window
```

* **Capture without a feedback loop.** The overlay calls
  `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)`, so the desktop
  duplication sees the screen *underneath* it.
  - This is why Windows 10 2004+ is required. On older builds the flag
    silently behaves like `WDA_MONITOR`, and the screen would turn black.
* **Zero CPU pixel work.** The captured frame is copied GPU→GPU. One full-screen
  triangle runs the whole simulation. Nothing is read back to the CPU, except
  for screenshots.
* **Idle costs nothing.**
  - Frames are produced only when Desktop Duplication reports a change.
  - Some Windows 11 builds still wake `AcquireNextFrame` when a capture-excluded
    window presents. Without a guard, the overlay would re-trigger itself every
    vsync. A GPU **occlusion query** therefore counts the pixels that differ
    between the new and the current frame, and identical frames are dropped.
    On a static desktop the overlay presents nothing.
* **Low latency.**
  - Flip-model swap chain through DirectComposition, maximum frame latency of 1,
    and a render thread separate from the UI thread.
  - Added latency is about one refresh.
  - At 4K the per-frame cost is one texture copy plus one pass that does a few
    dozen ALU operations per pixel.
* **Click-through and capture exclusion are verified at start-up, not assumed.**
  - Windows does not document which window styles `SetWindowDisplayAffinity`
    accepts. On some Windows 11 builds it rejects certain layered windows.
  - The app therefore tries a short list of window recipes in order. The first
    is the composition-based recipe of Microsoft's PowerToys Mouse Highlighter.
    The last is a classic redirected layered window.
  - Each candidate must pass two runtime tests:
    1. **Capture probe.** For about 2 s, a 6×6-pixel pseudo-random patch is drawn
       in the top-left corner. If those pixels ever come back through Desktop
       Duplication, the window is not really excluded, and the next recipe is tried.
    2. **Click-through test.** The window under the overlay's centre must not be
       the overlay.
  - The recipe that works is remembered in the settings file.
* **Rotation, DPI, multi-GPU.**
  - The app is per-monitor DPI aware (v2).
  - Rotated (portrait) monitors are handled.
  - The D3D device is created on the adapter that drives the chosen monitor,
    which hybrid-GPU laptops need.
  - Display-mode changes, the UAC secure desktop and GPU resets are recovered
    automatically.

## The science: how each simulation is built

All maths is done on **linear** RGB. Simulating directly on gamma-encoded
values is the most common error in CVD simulators and makes results far too dark.
Each pixel goes through these steps:

1. Decode with the exact sRGB EOTF (IEC 61966-2-1). A pure 2.2 gamma is
   available in the tray menu for displays that use it.
2. Apply the operator `out = (dot(n, rgb) ≥ 0 ? A : B) · rgb`.
3. Clip to the display gamut.
4. Re-encode.

Every model below fits this one piecewise-linear form, so all modes and all
views share a single branch-free shader.

### Colour space: linear sRGB → LMS cone space

* **Cone fundamentals: Smith & Pokorny (1975).** These are the fundamentals
  used by Brettel et al. and Viénot et al. They are also the reference model in
  most CVD-simulation evaluations.
* The Smith & Pokorny fundamentals are defined on **Judd–Vos-corrected XYZ**,
  not CIE 1931 XYZ. Following Viénot et al. (1999), the sRGB/Rec.709 primaries
  and D65 white are expressed as Judd–Vos chromaticities to build
  `LMS_from_linearRGB`.

### Dichromacy: Brettel, Viénot & Mollon (1997), the default

* A dichromat confuses colours along lines parallel to the missing cone axis.
* The reduced colour space is two half-planes through the neutral axis and two
  monochromatic **anchor stimuli**. These are hues that unilateral dichromats
  name the same in both eyes:
  - **475 nm and 575 nm** for protans and deutans.
  - **485 nm and 660 nm** for tritans.
* A separation plane, containing the neutral axis and the confusion direction,
  chooses which half-plane each colour projects onto.
* The neutral axis is the display's **D65 white** rather than equal-energy E.
  This is the choice Viénot et al. made in 1999. It keeps white exactly white
  and reduces gamut clipping.
* Anchor LMS values come from the Judd–Vos CMF table. They were independently
  checked against the Smith & Pokorny spectral data and agree within 0.1°.

### Dichromacy: Viénot, Brettel & Mollon (1999)

* A single plane through black, white, the display blue and the display yellow.
  This collapses the model to one 3×3 matrix.
* It is practically indistinguishable from Brettel 1997 for protans and deutans.
* It is not defined for tritans, so tritanopia always uses Brettel 1997.

### Anomalous trichromacy: Machado, Oliveira & Fernandes (2009)

* A physiologically based model. The anomalous pigment's absorption spectrum is
  shifted, then the cone signals pass through an opponent-colour stage. The
  model was validated against CVD observers.
* Severity maps to the size of the spectral shift. For protanomaly and
  deuteranomaly, 100 % corresponds to a **20 nm** shift, which approximately
  equals dichromacy.
* The authors' published matrices, at 0.1 steps, are interpolated linearly
  **within the correct bracket**.
  - colour-science 0.4.7 extrapolates from the *next* bracket instead, for
    example 0.6 → 0.7 for a severity of 0.55. Its values therefore differ by up
    to about 0.005 between the tenths.
* **Caveat: tritanomaly.** Machado et al. model it with the same shift paradigm,
  using a different shift range. They describe it as an approximation of the
  real phenomenon, which involves S-pigment loss rather than a shift. Treat
  tritanomaly as indicative.

### Achromatopsia: rod monochromacy

* Typical complete achromats are *functional rod monochromats*. Their spectral
  sensitivity follows the **CIE 1951 scotopic function V′(λ)**, which peaks near
  507 nm (Hess et al. 1989; Nordby & Sharpe 1988). It does not follow the
  photopic luminance Y.
* The simulation is therefore **not** a "grayscale" filter. Reds look very dark,
  and blue-greens look bright:

  | sRGB primary | photopic grey (Y) | rod-monochromat grey (this tool) |
  |---|---|---|
  | red (255,0,0) | 127 | **49** |
  | green (0,255,0) | 220 | 204 |
  | blue (0,0,255) | 76 | **163** |

* **Why the weights are computed spectrally.**
  - Cone signals are a linear function of CIE XYZ, because that is what colour
    matching functions are. Rod signals are not. Two metameric pixels can give
    different rod responses.
  - The rod response of a pixel therefore depends on the monitor's actual
    primary spectra.
  - `tools/derive_matrices.py` integrates V′(λ) against measured primary spectra
    of two very different displays: a CRT (Brainard 1997) and an Apple LCD.
    It averages the two. The spread is ±0.021.
  - The classic linear XYZ approximation of V′ (`−0.70X + 1.04Y + 0.43Z`) is
    printed for comparison. It gives a non-physical negative weight for red, so
    it is not used.
* **Colour only.** Achromatopsia also causes low acuity (about 20/200),
  photophobia and nystagmus. These depend on viewing distance and luminance and
  are not simulated.

### Blue-cone monochromacy

At display luminances, vision runs on the S cones alone. The rods are largely
saturated. The output is the Smith & Pokorny S-cone signal normalised so that
white stays white. Blues look bright; reds and yellows look nearly black.

---

## Verification

| Check | Result |
|---|---|
| `tools/derive_matrices.py` rebuilds every matrix from published data and cross-checks them against libDaltonLens (public domain, independent) | Brettel 1997: max element difference 3 × 10⁻⁴. Viénot 1999: 3 × 10⁻⁵. Machado: white preserved. All checks pass. |
| `tests/verify_cpu.cpp` runs a CPU replica of the shader over a 64³ sRGB grid (262 144 colours) against libDaltonLens's published matrices and procedure | **Max difference 1/255** for all five dichromat cases. The single level comes from the reference truncating where the GPU rounds. |
| Grey-axis invariance, for every mode × model | every neutral grey stays within 1/255 |
| HLSL front-end validation (glslang) | all five entry points compile |
| `x86_64-w64-mingw32-g++ -Wall -Wextra` | no warnings. Imports: `d3d11`, `dxgi`, `dcomp`, `user32`, `gdi32`, `shell32`, `ole32`, `msvcrt` only. |

Run the checks yourself:

```sh
pip install numpy colour-science
python tools/derive_matrices.py            # regenerates src/cvd_matrices.h
g++ -std=c++17 -O2 -Isrc tests/verify_cpu.cpp src/simulation.cpp -o verify && ./verify
```

## Limitations and honest caveats

* **Your display must actually be sRGB.**
  - The models assume sRGB primaries and the sRGB transfer curve.
  - On a wide-gamut monitor running in its native mode, select the monitor's
    sRGB mode for accurate results.
  - With HDR enabled in Windows, Desktop Duplication receives an OS-converted
    SDR image. Results are approximate; turn HDR off for colour-critical checks.
* **These are population models.**
  - Individual dichromats and anomalous trichromats vary.
  - Simulations reproduce *which colours are confused* with high confidence.
  - The *exact hue* a dichromat experiences is inherently unknowable. Brettel's
    anchors are the best available evidence: reports from people with one
    colour-normal and one dichromatic eye.
* **Exclusive full-screen games** cannot be overlaid by any window. Use
  borderless-windowed mode, which is the default in most modern games.
* **DRM-protected video** (some streaming apps) appears black in any capture.
* **The mouse cursor** is drawn by Windows above all windows, so it is not simulated.
* **Labels and the wipe divider** are drawn on top of your content. Toggle them
  with **L**.
* **Rotated monitors.** If a rotated monitor ever shows a mis-rotated image, set
  `RotationOverride` in the settings file (1 = none, 2 = 90°, 3 = 180°, 4 = 270°).

## Troubleshooting

Every start writes a diagnostic log to `%APPDATA%\CVDSimOverlay\overlay.log`.
It records the Windows build, the monitors, each window recipe tried with the
Windows error code, the capture-probe result, and the graphics adapter. If the
overlay refuses to start, that file shows exactly which step failed.

## Settings file

Location: `%APPDATA%\CVDSimOverlay\settings.ini`. It can be opened from the tray
menu. Most keys are written automatically.

| Key | Values |
|---|---|
| `HotkeyModifiers` | for example `Ctrl+Alt+Shift` (default) or `Win+Alt`. Restart after changing. |
| `OverlayConfig` | index of the window recipe that passed the start-up tests (set automatically; `0` re-runs the full search) |
| `Transfer` | `0` = sRGB EOTF (default), `1` = pure gamma 2.2 |
| `RotationOverride` | `-1` = automatic (default), or 1–4 |
| `Mode`, `Layout`, `DichromatModel`, `Severity`, `Divider`, `DividerFollowsMouse`, `Labels`, `Monitor` | remembered state |

## Continuous integration (GitHub Actions)

`.github/workflows/build.yml` runs on every push and pull request, and can also
be started by hand from the Actions tab.

| Job | What it does |
|---|---|
| **Verify colour science** | Re-derives every matrix from published data and fails if `src/cvd_matrices.h` differs. Runs the CPU replica of the shader against the reference (max 1/255). Validates all HLSL entry points. |
| **Build Windows x64 exe** | Cross-compiles with MinGW-w64 on Ubuntu 24.04 and checks that the exe imports only Windows system DLLs. Uploads `CVDSimOverlay.exe`, the README and the license as a workflow artifact. |
| **Publish release** | Runs only when you push a tag starting with `v`, for example `git tag v1.1.0 && git push origin v1.1.0`. Creates a GitHub Release with the zip attached. |

To download a build: open the **Actions** tab, select a run, then download the
artifact at the bottom of the run's page.

To show a status badge, add this line with your own user and repository names:
`![Build](https://github.com/<user>/<repo>/actions/workflows/build.yml/badge.svg)`

## Building from source

* **Linux, macOS or WSL (cross-compile):**
  `sudo apt install mingw-w64 && ./build.sh` produces `dist/CVDSimOverlay.exe`.
  The C++ runtime is linked statically.
* **Windows with Visual Studio 2019+:**
  `cmake -B build -A x64 && cmake --build build --config Release`. This uses
  the static CRT, so no VC++ redistributable is needed.

### Source layout

| Path | Role |
|---|---|
| `src/main.cpp` | app, tray, hotkeys, overlay window, render thread |
| `src/capture.*` | DXGI Desktop Duplication, with double-buffered frames |
| `src/renderer.*` | D3D11 and DirectComposition presentation, GPU change detection, screenshots |
| `src/shaders.hlsl` | the simulation shader, embedded as a resource |
| `src/simulation.*` | modes, and assembly of the operators |
| `src/cvd_matrices.h` | generated constants |
| `src/textlabel.*` | HUD text (GDI → texture) |
| `tools/derive_matrices.py` | derivation and cross-checks |
| `tests/verify_cpu.cpp` | pipeline verification |

## References

1. Brettel H, Viénot F, Mollon JD (1997). Computerized simulation of color appearance for dichromats. *J. Opt. Soc. Am. A* 14(10):2647–2655. doi:10.1364/JOSAA.14.002647
2. Viénot F, Brettel H, Mollon JD (1999). Digital video colourmaps for checking the legibility of displays by dichromats. *Color Res. Appl.* 24(4):243–252.
3. Machado GM, Oliveira MM, Fernandes LAF (2009). A physiologically-based model for simulation of color vision deficiency. *IEEE TVCG* 15(6):1291–1298. doi:10.1109/TVCG.2009.113. Matrices: https://www.inf.ufrgs.br/~oliveira/pubs_files/CVD_Simulation/CVD_Simulation.html
4. Smith VC, Pokorny J (1975). Spectral sensitivity of the foveal cone photopigments between 400 and 500 nm. *Vision Res.* 15(2):161–171.
5. Vos JJ (1978). Colorimetric and photometric properties of a 2° fundamental observer. *Color Res. Appl.* 3(3):125–128.
6. IEC 61966-2-1:1999. Default RGB colour space – sRGB.
7. CIE (1951). Scotopic luminous efficiency function V′(λ).
8. Hess RF, Mullen KT, Sharpe LT, Zrenner E (1989). The photoreceptors in atypical achromatopsia. *J. Physiol.* 417:123–149. doi:10.1113/jphysiol.1989.sp017794
9. Nordby K, Sharpe LT (1988). The directional sensitivity of the photoreceptors in the human achromat. *J. Physiol.* 399:267–281. doi:10.1113/jphysiol.1988.sp017079
10. Gardner JC et al. (2009). Blue cone monochromacy: causative mutations and associated phenotypes. *Mol. Vis.* 15:876–884.
11. Birch J (2012). Worldwide prevalence of red-green color deficiency. *J. Opt. Soc. Am. A* 29(3):313–320. doi:10.1364/JOSAA.29.000313
12. Burrus N (2021). Understanding CVD simulation. DaltonLens, https://daltonlens.org/understanding-cvd-simulation/, and libDaltonLens (public domain), used as the independent reference.
13. Microsoft. `SetWindowDisplayAffinity` (`WDA_EXCLUDEFROMCAPTURE`, Windows 10 2004+). Desktop Duplication API. PowerToys MouseUtils (click-through composition window recipe).

Data for the derivations (Smith & Pokorny fundamentals, CIE 1931 CMFs, CIE 1951
V′(λ), the Judd–Vos V(λ), the display primary spectra and the Machado matrices)
are taken from the colour-science package's bundled datasets.

## License

MIT for the source code. The published model matrices belong to their authors
and are used for scientific reproduction with citation.
