// simulation.cpp - builds the per-pixel operator for each simulated vision type.
//
// Every operator acts on LINEAR sRGB.  The numeric data come from
// cvd_matrices.h, generated and cross-checked by tools/derive_matrices.py.
#include "simulation.h"
#include "cvd_matrices.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace cvd {

static void Copy3(float dst[3][3], const M3& src) { std::memcpy(dst, src.m, sizeof(float) * 9); }

static Operator FromSingle(const M3& m) {
    Operator op{};
    Copy3(op.A, m);
    Copy3(op.B, m);
    return op;  // n = 0 -> always A (== B)
}

static Operator FromBrettel(const M3& a, const M3& b, const V3& n) {
    Operator op{};
    Copy3(op.A, a);
    Copy3(op.B, b);
    std::memcpy(op.n, n.v, sizeof(op.n));
    return op;
}

static Operator FromWeights(const V3& w) {
    // Monochromacy: every output channel equals the photoreceptor signal, so the
    // result is a neutral grey whose linear luminance equals that signal.
    M3 m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m.m[r][c] = w.v[c];
    return FromSingle(m);
}

Operator IdentityOperator() {
    M3 id{};
    id.m[0][0] = id.m[1][1] = id.m[2][2] = 1.0f;
    return FromSingle(id);
}

// Machado et al. publish matrices at severity steps of 0.1; intermediate
// severities are linearly interpolated, as the authors suggest.
static Operator Machado(const M3 table[11], float severity) {
    severity = std::clamp(severity, 0.0f, 1.0f);
    float x = severity * 10.0f;
    int i = std::min(9, static_cast<int>(std::floor(x)));
    float f = x - static_cast<float>(i);
    M3 m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m.m[r][c] = table[i].m[r][c] * (1.0f - f) + table[i + 1].m[r][c] * f;
    return FromSingle(m);
}

static Operator Dichromat(int type /*0 P,1 D,2 T*/, DichromatModel model) {
    switch (model) {
    case DichromatModel::Vienot1999:
        if (type == 0) return FromSingle(kVienot_protan);
        if (type == 1) return FromSingle(kVienot_deutan);
        break;  // Vienot 1999 does not define tritanopia -> Brettel 1997
    case DichromatModel::Machado2009:
        if (type == 0) return FromSingle(kMachado_protan[10]);
        if (type == 1) return FromSingle(kMachado_deutan[10]);
        return FromSingle(kMachado_tritan[10]);
    default: break;
    }
    if (type == 0) return FromBrettel(kBrettel_protan_A, kBrettel_protan_B, kBrettel_protan_N);
    if (type == 1) return FromBrettel(kBrettel_deutan_A, kBrettel_deutan_B, kBrettel_deutan_N);
    return FromBrettel(kBrettel_tritan_A, kBrettel_tritan_B, kBrettel_tritan_N);
}

Operator BuildOperator(Mode mode, DichromatModel model, float severity) {
    switch (mode) {
    case Mode::Protanopia:    return Dichromat(0, model);
    case Mode::Deuteranopia:  return Dichromat(1, model);
    case Mode::Tritanopia:    return Dichromat(2, model);
    case Mode::Protanomaly:   return Machado(kMachado_protan, severity);
    case Mode::Deuteranomaly: return Machado(kMachado_deutan, severity);
    case Mode::Tritanomaly:   return Machado(kMachado_tritan, severity);
    case Mode::Achromatopsia: return FromWeights(kRodWeights);
    case Mode::BlueCone:      return FromWeights(kSConeWeights);
    default:                  return IdentityOperator();
    }
}

bool ModeUsesSeverity(Mode m) {
    return m == Mode::Protanomaly || m == Mode::Deuteranomaly || m == Mode::Tritanomaly;
}

const wchar_t* ModeName(Mode m) {
    switch (m) {
    case Mode::Normal:        return L"Normal vision";
    case Mode::Protanopia:    return L"Protanopia";
    case Mode::Deuteranopia:  return L"Deuteranopia";
    case Mode::Tritanopia:    return L"Tritanopia";
    case Mode::Achromatopsia: return L"Achromatopsia";
    case Mode::Protanomaly:   return L"Protanomaly";
    case Mode::Deuteranomaly: return L"Deuteranomaly";
    case Mode::Tritanomaly:   return L"Tritanomaly";
    case Mode::BlueCone:      return L"Blue-cone monochromacy";
    default:                  return L"?";
    }
}

const wchar_t* ModeFileTag(Mode m) {
    switch (m) {
    case Mode::Normal:        return L"normal";
    case Mode::Protanopia:    return L"protanopia";
    case Mode::Deuteranopia:  return L"deuteranopia";
    case Mode::Tritanopia:    return L"tritanopia";
    case Mode::Achromatopsia: return L"achromatopsia";
    case Mode::Protanomaly:   return L"protanomaly";
    case Mode::Deuteranomaly: return L"deuteranomaly";
    case Mode::Tritanomaly:   return L"tritanomaly";
    case Mode::BlueCone:      return L"bluecone";
    default:                  return L"unknown";
    }
}

const wchar_t* ModelName(DichromatModel m) {
    switch (m) {
    case DichromatModel::Brettel1997: return L"Brettel et al. 1997";
    case DichromatModel::Vienot1999:  return L"Viénot et al. 1999";
    case DichromatModel::Machado2009: return L"Machado et al. 2009";
    default:                          return L"?";
    }
}

const wchar_t* LayoutName(Layout l) {
    switch (l) {
    case Layout::Full:       return L"Full screen";
    case Layout::Wipe:       return L"Wipe (original | simulated)";
    case Layout::SideBySide: return L"Side by side (left half cloned)";
    case Layout::QuadClone:  return L"Quad: top-left cloned as P / D / T";
    case Layout::QuadScaled: return L"Quad: whole screen at 50% as P / D / T";
    default:                 return L"?";
    }
}

const wchar_t* TransferName(Transfer t) {
    return t == Transfer::Gamma22 ? L"Pure gamma 2.2" : L"sRGB (IEC 61966-2-1)";
}

std::wstring DescribeMode(Mode mode, DichromatModel model, float severity) {
    std::wstring s = ModeName(mode);
    const wchar_t* dot = L" · ";
    switch (mode) {
    case Mode::Protanopia:
    case Mode::Deuteranopia:
        s += dot; s += ModelName(model); break;
    case Mode::Tritanopia:
        s += dot;
        s += (model == DichromatModel::Vienot1999) ? ModelName(DichromatModel::Brettel1997) : ModelName(model);
        break;
    case Mode::Protanomaly:
    case Mode::Deuteranomaly:
    case Mode::Tritanomaly: {
        wchar_t buf[32];
        std::swprintf(buf, 32, L" %d%%", static_cast<int>(std::lround(severity * 100.0f)));
        s += buf; s += dot; s += ModelName(DichromatModel::Machado2009);
        break;
    }
    case Mode::Achromatopsia: s += L" (rod monochromacy)"; break;
    case Mode::BlueCone:      s += L" (S cones only)"; break;
    default: break;
    }
    return s;
}

} // namespace cvd
