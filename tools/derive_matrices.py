#!/usr/bin/env python3
"""
derive_matrices.py - derive every colour-vision simulation operator used by the
overlay from first principles and published data, cross-check them against
independent reference implementations, and emit src/cvd_matrices.h.

Every operator is expressed in one uniform form, evaluated per pixel on the GPU
in *linear* sRGB:

        out = ( dot(n, rgb) >= 0 ? A : B ) * rgb

  * Brettel 1997 dichromacy : two half-plane projections A, B and the
                               separation-plane normal n (in RGB space)
  * Vienot 1999 dichromacy  : A == B (single plane), n = 0
  * Machado 2009 anomalous  : A == B (published 3x3), n = 0
  * Monochromacy            : A == B, every row = the luminance weights

Requirements:  pip install numpy colour-science
Data sources (all bundled in colour-science, cited in README):
  - Smith & Pokorny (1975) cone fundamentals
  - CIE 1931 2-degree colour matching functions
  - CIE 1951 scotopic luminous efficiency V'(lambda)
  - Machado, Oliveira & Fernandes (2009) published matrices
"""
import sys, os
import numpy as np
import colour
from colour.blindness import CVD_MATRICES_MACHADO2010

np.set_printoptions(precision=6, suppress=True)
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "src", "cvd_matrices.h")

# ---------------------------------------------------------------------------
# 1. Display model: linear sRGB -> Judd-Vos corrected XYZ
# ---------------------------------------------------------------------------
# The Smith & Pokorny fundamentals are a linear transform of the Judd-Vos
# modified XYZ CMFs, not of CIE 1931 XYZ.  Following Vienot, Brettel & Mollon
# (1999) we express the display primaries' chromaticities in Judd-Vos XYZ.
# The values below are the Rec.709/sRGB primaries & D65 converted to Judd-Vos
# chromaticities (Vienot et al. 1999, Table 1 procedure; as used by DaltonLens).
def xyz_from_rgb_primaries(r, g, b, w):
    def xyz(c):  # chromaticity -> XYZ with Y = 1
        x, y = c
        return np.array([x / y, 1.0, (1 - x - y) / y])
    P = np.stack([xyz(r), xyz(g), xyz(b)], axis=1)
    S = np.linalg.solve(P, xyz(w))          # scale so that RGB(1,1,1) -> white, Y=1
    return P * S

XYZJV_from_RGB = xyz_from_rgb_primaries([0.6384, 0.3326], [0.3018, 0.6008],
                                        [0.1530, 0.0682], [0.3157, 0.3345])
XYZ1931_from_RGB = xyz_from_rgb_primaries([0.64, 0.33], [0.30, 0.60],
                                          [0.15, 0.06], [0.3127, 0.3290])

# Smith & Pokorny (1975) cone fundamentals in Judd-Vos XYZ (Vienot 1999 eq. 3)
LMS_from_XYZJV = np.array([[ 0.15514, 0.54312, -0.03286],
                           [-0.15514, 0.45684,  0.03286],
                           [ 0.0,     0.0,      0.01608]])

LMS_from_RGB = LMS_from_XYZJV @ XYZJV_from_RGB
RGB_from_LMS = np.linalg.inv(LMS_from_RGB)

# ---------------------------------------------------------------------------
# 2. Spectral anchors, in the same LMS units
# ---------------------------------------------------------------------------
# colour-science ships the Smith & Pokorny fundamentals as peak-normalised
# spectra.  Those differ from LMS_from_XYZJV by an unknown per-channel scale k.
#  * L and M: by construction L + M = Y_JV (rows 1+2 of the matrix sum to
#    [0, 1, 0]), so kL, kM follow from a least-squares fit against the
#    Judd-Vos photopic luminosity function V_M(lambda) shipped by colour-science.
#  * S: S = 0.01608 * zbar_JV.  zbar_JV is not shipped, so the scale is tied to
#    the Judd-Vos table values (CVRL "ciexyzjv") at 475 and 485 nm.
# The anchor LMS values are then SP(lambda)/k.
SP = colour.MSDS_CMFS["Smith & Pokorny 1975 Normal Trichromats"]
CIE31 = colour.MSDS_CMFS["CIE 1931 2 Degree Standard Observer"]
VJV = colour.SDS_LEFS["Judd-Vos Modified CIE 1978 Photopic Standard Observer"]

# Judd-Vos XYZ at the anchor wavelengths (CVRL ciexyzjv table)
xyzjv_table = {475: [0.13287, 0.11284, 0.9422], 575: [0.84394, 0.91558, 0.00197],
               485: [0.05699, 0.16987, 0.5864], 660: [0.16161, 0.061, 0.00001]}

wl = np.arange(400, 700, 5)
Asys = np.array([[SP[w][0], SP[w][1]] for w in wl])
inv_k, *_ = np.linalg.lstsq(Asys, np.array([VJV[w] for w in wl]), rcond=None)
k = np.zeros(3)
k[0], k[1] = 1.0 / inv_k[0], 1.0 / inv_k[1]
k[2] = np.mean([SP[nm][2] / (LMS_from_XYZJV @ np.array(xyzjv_table[nm]))[2] for nm in (475, 485)])
print("LMS scale factors k =", k)

def lms_anchor_spectral(nm):
    return np.asarray(SP[nm]) / k

def lms_anchor(nm):
    # Primary source: Judd-Vos table (5 significant digits).  The Smith & Pokorny
    # spectra are tabulated to only 3 significant digits, so they serve as an
    # independent validation of the anchor directions (below).
    return LMS_from_XYZJV @ np.array(xyzjv_table[nm])

def angle_deg(a, b):
    a, b = np.asarray(a, float), np.asarray(b, float)
    return np.degrees(np.arccos(np.clip(np.dot(a, b) / np.linalg.norm(a) / np.linalg.norm(b), -1, 1)))

print("== Anchor check (Smith-Pokorny spectra vs Judd-Vos-table anchors) ==")
for nm in xyzjv_table:
    ours = lms_anchor_spectral(nm)
    ref = lms_anchor(nm)
    print(f"  {nm} nm  angle between LMS directions = {angle_deg(ours, ref):.3f} deg")

# ---------------------------------------------------------------------------
# 3. Brettel, Vienot & Mollon (1997)
# ---------------------------------------------------------------------------
lms_white = LMS_from_RGB @ np.ones(3)   # neutral axis = display white (D65)

def projection(n, d):
    """Matrix replacing LMS component d so that the result lies in plane n.x=0."""
    H = np.eye(3)
    H[d, :] = -n / n[d]
    H[d, d] = 0.0
    return H

def brettel(d):
    a1, a2 = (lms_anchor(475), lms_anchor(575)) if d in (0, 1) else (lms_anchor(485), lms_anchor(660))
    n1, n2 = np.cross(lms_white, a1), np.cross(lms_white, a2)
    e = np.zeros(3); e[d] = 1
    nsep = np.cross(lms_white, e)       # plane containing neutral axis and confusion direction
    if np.dot(nsep, a1) < 0:
        n1, n2, a1, a2 = n2, n1, a2, a1
    A = RGB_from_LMS @ projection(n1, d) @ LMS_from_RGB
    B = RGB_from_LMS @ projection(n2, d) @ LMS_from_RGB
    n_rgb = nsep @ LMS_from_RGB
    n_rgb = n_rgb / np.abs(n_rgb).max()   # scale is irrelevant (sign test only)
    return A, B, n_rgb

def vienot(d):
    if d in (0, 1):   # plane through black, white, blue and yellow (Vienot 1999)
        n = np.cross(LMS_from_RGB @ [1, 1, 0], LMS_from_RGB @ [0, 0, 1])
    else:             # not defined by Vienot for tritans; fall back handled in C++
        n = np.cross(LMS_from_RGB @ [0, 1, 1], LMS_from_RGB @ [1, 0, 0])
    M = RGB_from_LMS @ projection(n, d) @ LMS_from_RGB
    return M

names = ["protan", "deutan", "tritan"]
BRETTEL = {names[d]: brettel(d) for d in range(3)}
VIENOT = {names[d]: vienot(d) for d in range(3)}

# Reference values: libDaltonLens (public domain), computed independently.
REF_BRETTEL = {
 "protan": ([[0.14980, 1.19548, -0.34528], [0.10764, 0.84864, 0.04372], [0.00384, -0.00540, 1.00156]],
            [[0.14570, 1.16172, -0.30742], [0.10816, 0.85291, 0.03892], [0.00386, -0.00524, 1.00139]]),
 "deutan": ([[0.36477, 0.86381, -0.22858], [0.26294, 0.64245, 0.09462], [-0.02006, 0.02728, 0.99278]],
            [[0.37298, 0.88166, -0.25464], [0.25954, 0.63506, 0.10540], [-0.01980, 0.02784, 0.99196]]),
 "tritan": ([[1.01277, 0.13548, -0.14826], [-0.01243, 0.86812, 0.14431], [0.07589, 0.80500, 0.11911]],
            [[0.93678, 0.18979, -0.12657], [0.06154, 0.81526, 0.12320], [-0.37562, 1.12767, 0.24796]]),
}
REF_VIENOT = {
 "protan": [[0.11238, 0.88762, 0.0], [0.11238, 0.88762, 0.0], [0.00401, -0.00401, 1.0]],
 "deutan": [[0.29275, 0.70725, 0.0], [0.29275, 0.70725, 0.0], [-0.02234, 0.02234, 1.0]],
}

print("\n== Brettel 1997 vs libDaltonLens (max abs diff) ==")
ok = True
for nm in names:
    A, B, n = BRETTEL[nm]
    dA = np.abs(A - np.array(REF_BRETTEL[nm][0])).max()
    dB = np.abs(B - np.array(REF_BRETTEL[nm][1])).max()
    print(f"  {nm}: A {dA:.5f}  B {dB:.5f}   white->{A @ np.ones(3)}")
    ok &= dA < 1e-3 and dB < 1e-3
print("\n== Vienot 1999 vs libDaltonLens ==")
for nm in ("protan", "deutan"):
    d = np.abs(VIENOT[nm] - np.array(REF_VIENOT[nm])).max()
    print(f"  {nm}: {d:.5f}")
    ok &= d < 5e-3

# ---------------------------------------------------------------------------
# 4. Machado, Oliveira & Fernandes (2009): published matrices, 0.1 steps
# ---------------------------------------------------------------------------
MACHADO = {}
for key, nm in (("Protanomaly", "protan"), ("Deuteranomaly", "deutan"), ("Tritanomaly", "tritan")):
    MACHADO[nm] = [np.array(CVD_MATRICES_MACHADO2010[key][round(s / 10, 1)]) for s in range(11)]
print("\n== Machado 2009: white preservation (row sums) at severity 1 ==")
for nm in names:
    print(f"  {nm}: {MACHADO[nm][10].sum(axis=1)}")
# Cross-check one published value against the authors' web page:
# Tritanomaly 1.0 row 1 = [1.255528, -0.076749, -0.178779]
assert abs(MACHADO["tritan"][10][0][0] - 1.255528) < 1e-6

# ---------------------------------------------------------------------------
# 5. Rod monochromacy (typical complete achromatopsia)
# ---------------------------------------------------------------------------
# Achromats' spectral sensitivity follows the CIE scotopic function V'(lambda)
# (Hess, Mullen, Sharpe & Zrenner 1989; Nordby & Sharpe 1988).
# IMPORTANT: unlike cone signals, rod signals are NOT a function of CIE XYZ
# (V' is not a linear combination of the CMFs), so the rod response to a pixel
# depends on the display's actual primary spectra.  For measured display
# primary SPDs we compute each primary's scotopic/photopic ratio and apply it
# to the sRGB primaries' luminances.  Two very different real displays
# (Brainard 1997 CRT phosphors; Apple Studio Display LCD) are averaged and
# their spread is reported.  The classic linear-XYZ approximation is printed
# for comparison only (it gives a non-physical negative red weight).
VS = colour.SDS_LEFS["CIE 1951 Scotopic Standard Observer"]
wl = np.arange(400, 701, 1)
X = np.array([CIE31[w] for w in wl])
v = np.array([VS[w] for w in wl])
coef, *_ = np.linalg.lstsq(X, v, rcond=None)
lin_w = coef @ XYZ1931_from_RGB
lin_w = lin_w / lin_w.sum()
print(f"\n== Linear XYZ fit of V': {coef[0]:+.4f} X {coef[1]:+.4f} Y {coef[2]:+.4f} Z "
      f"-> sRGB weights {lin_w}  (comparison only)")

Y_srgb = XYZ1931_from_RGB[1]
estimates = []
for key in ("Typical CRT Brainard 1997", "Apple Studio Display"):
    d = colour.MSDS_DISPLAY_PRIMARIES[key].copy().align(colour.SpectralShape(400, 700, 5))
    w5, spd = d.wavelengths, d.values
    vs5 = np.array([VS[x] for x in w5])
    yb5 = np.array([CIE31[x][1] for x in w5])
    ratio = (spd * vs5[:, None]).sum(0) / (spd * yb5[:, None]).sum(0)   # S/P ratio per primary
    wgt = ratio * Y_srgb
    estimates.append(wgt / wgt.sum())
    print(f"   {key:28s} rod weights {estimates[-1]}")
rod_w = np.mean(estimates, axis=0)
rod_w = rod_w / rod_w.sum()
rod_spread = np.abs(estimates[0] - estimates[1]).max() / 2
print(f"== Rod weights used: {rod_w}  (+/- {rod_spread:.3f} between displays)")

# Photopic luminance (for reference / "grayscale" comparison)
lum_w = XYZ1931_from_RGB[1] / XYZ1931_from_RGB[1].sum()

# ---------------------------------------------------------------------------
# 6. Blue-cone monochromacy: S cones carry photopic vision (rods saturate).
# ---------------------------------------------------------------------------
s_w = LMS_from_RGB[2] / LMS_from_RGB[2].sum()
print(f"== S-cone weights for linear sRGB: {s_w}")

if not ok:
    print("\nCROSS-CHECK FAILED", file=sys.stderr)
    sys.exit(1)
print("\nAll cross-checks passed.")

# ---------------------------------------------------------------------------
# Emit C++ header
# ---------------------------------------------------------------------------
def m3(M):
    return "{ " + ", ".join(f"{{ {r[0]: .7f}f, {r[1]: .7f}f, {r[2]: .7f}f }}" for r in np.asarray(M)) + " }"

def v3(x):
    return f"{{ {x[0]: .7f}f, {x[1]: .7f}f, {x[2]: .7f}f }}"

with open(OUT, "w", newline="\n") as f:
    f.write("// AUTO-GENERATED by tools/derive_matrices.py -- do not edit by hand.\n")
    f.write("// All operators act on LINEAR sRGB (IEC 61966-2-1 primaries, D65 white).\n")
    f.write("// LMS model: Smith & Pokorny (1975) fundamentals via Judd-Vos XYZ, as in\n")
    f.write("// Brettel, Vienot & Mollon (1997) and Vienot, Brettel & Mollon (1999).\n#pragma once\n\n")
    f.write("namespace cvd {\n\nstruct M3 { float m[3][3]; };\nstruct V3 { float v[3]; };\n\n")
    f.write("// Brettel 1997: half-plane A when dot(n, rgb) >= 0, else B.\n")
    f.write("// Anchors: 475/575 nm (protan, deutan), 485/660 nm (tritan); neutral = D65 display white.\n")
    for nm in names:
        A, B, n = BRETTEL[nm]
        f.write(f"static const M3 kBrettel_{nm}_A = {{ {m3(A)} }};\n")
        f.write(f"static const M3 kBrettel_{nm}_B = {{ {m3(B)} }};\n")
        f.write(f"static const V3 kBrettel_{nm}_N = {{ {v3(n)} }};\n")
    f.write("\n// Vienot 1999 single plane (black, white, blue, yellow). Protan/deutan only.\n")
    for nm in ("protan", "deutan"):
        f.write(f"static const M3 kVienot_{nm} = {{ {m3(VIENOT[nm])} }};\n")
    f.write("\n// Machado, Oliveira & Fernandes 2009, published matrices, severity 0.0..1.0 step 0.1\n")
    for nm in names:
        f.write(f"static const M3 kMachado_{nm}[11] = {{\n")
        for s in range(11):
            f.write(f"    {{ {m3(MACHADO[nm][s])} }},\n")
        f.write("};\n")
    f.write("\n// Rod monochromacy: CIE 1951 scotopic V'(lambda) integrated against measured display\n")
    f.write(f"// primary spectra (CRT + LCD average, spread +/-{rod_spread:.3f}), white = 1.\n")
    f.write(f"static const V3 kRodWeights = {{ {v3(rod_w)} }};\n")
    f.write("// Blue-cone monochromacy: Smith & Pokorny S-cone row, white = 1.\n")
    f.write(f"static const V3 kSConeWeights = {{ {v3(s_w)} }};\n")
    f.write("// Photopic luminance Y (CIE 1931) for reference.\n")
    f.write(f"static const V3 kPhotopicWeights = {{ {v3(lum_w)} }};\n")
    f.write("\n} // namespace cvd\n")
print("wrote", os.path.normpath(OUT))
