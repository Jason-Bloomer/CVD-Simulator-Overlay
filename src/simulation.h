// simulation.h - colour-vision simulation modes and their linear-RGB operators.
#pragma once
#include <string>

namespace cvd {

enum class Mode : int {
    Normal = 0,
    Protanopia,
    Deuteranopia,
    Tritanopia,
    Achromatopsia,   // typical complete achromatopsia = rod monochromacy
    Protanomaly,
    Deuteranomaly,
    Tritanomaly,
    BlueCone,        // blue-cone (S-cone) monochromacy
    Count
};

enum class DichromatModel : int { Brettel1997 = 0, Vienot1999, Machado2009, Count };

enum class Layout : int {
    Full = 0,     // whole monitor simulated
    Wipe,         // left of divider original, right simulated (same pixels)
    SideBySide,   // left half original, right half = simulated clone of left half
    QuadClone,    // top-left quadrant original, clones: protan / deutan / tritan
    QuadScaled,   // whole screen at 50%: original / protan / deutan / tritan
    Count
};

enum class Transfer : int { SRGB = 0, Gamma22, Count };

// out = (dot(n, rgb) >= 0 ? A : B) * rgb   (all in linear RGB)
struct Operator {
    float A[3][3];
    float B[3][3];
    float n[3];
};

Operator BuildOperator(Mode mode, DichromatModel model, float severity);
Operator IdentityOperator();

bool ModeUsesSeverity(Mode m);
const wchar_t* ModeName(Mode m);
const wchar_t* ModeFileTag(Mode m);
const wchar_t* ModelName(DichromatModel m);
const wchar_t* LayoutName(Layout l);
const wchar_t* TransferName(Transfer t);
// Full description for HUD, e.g. "Deuteranomaly 60% · Machado et al. 2009"
std::wstring DescribeMode(Mode mode, DichromatModel model, float severity);

} // namespace cvd
