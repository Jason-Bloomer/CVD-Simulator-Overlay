// verify_cpu.cpp - CPU replica of the PSMain colour pipeline (shaders.hlsl),
// checked against the independent public-domain reference libDaltonLens.
//
//   g++ -std=c++17 -O2 -I../src verify_cpu.cpp ../src/simulation.cpp -o verify
//
// The reference is the *published data* of libDaltonLens (public domain,
// https://github.com/DaltonLens/libDaltonLens), re-implemented here: its
// precomputed matrices and its per-pixel procedure (including its 8-bit
// encoding, which truncates rather than rounds).
//
// Also writes a 1:1 demo chart (PPM) for every mode, used by make_demo.py.
#include "simulation.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// ---- reference data transcribed from libDaltonLens.c ----
enum DLDeficiency { DLDeficiency_Protan, DLDeficiency_Deutan, DLDeficiency_Tritan };
struct DLBrettel { float m1[9], m2[9], n[3]; };
static const DLBrettel kDLBrettel[3] = {
    { { 0.14980f, 1.19548f, -0.34528f, 0.10764f, 0.84864f, 0.04372f, 0.00384f, -0.00540f, 1.00156f },
      { 0.14570f, 1.16172f, -0.30742f, 0.10816f, 0.85291f, 0.03892f, 0.00386f, -0.00524f, 1.00139f },
      { 0.00048f, 0.00393f, -0.00441f } },
    { { 0.36477f, 0.86381f, -0.22858f, 0.26294f, 0.64245f, 0.09462f, -0.02006f, 0.02728f, 0.99278f },
      { 0.37298f, 0.88166f, -0.25464f, 0.25954f, 0.63506f, 0.10540f, -0.01980f, 0.02784f, 0.99196f },
      { -0.00281f, -0.00611f, 0.00892f } },
    { { 1.01277f, 0.13548f, -0.14826f, -0.01243f, 0.86812f, 0.14431f, 0.07589f, 0.80500f, 0.11911f },
      { 0.93678f, 0.18979f, -0.12657f, 0.06154f, 0.81526f, 0.12320f, -0.37562f, 1.12767f, 0.24796f },
      { 0.03901f, -0.02788f, -0.01113f } },
};
static const float kDLVienot[2][9] = {
    { 0.11238f, 0.88762f, 0.00000f, 0.11238f, 0.88762f, -0.00000f, 0.00401f, -0.00401f, 1.00000f },
    { 0.29275f, 0.70725f, 0.00000f, 0.29275f, 0.70725f, -0.00000f, -0.02234f, 0.02234f, 1.00000f },
};
static float DLDecode(unsigned char v) {
    float fv = v / 255.f;
    if (fv < 0.04045f) return fv / 12.92f;
    return std::pow((fv + 0.055f) / 1.055f, 2.4f);
}
static unsigned char DLEncode(float v) {
    if (v <= 0.f) return 0;
    if (v >= 1.f) return 255;
    if (v < 0.0031308f) return (unsigned char)(0.5f + (v * 12.92 * 255.f));
    return (unsigned char)(0.f + 255.f * (std::pow(v, 1.f / 2.4f) * 1.055f - 0.055f));
}
static void DLSimulate(int def, bool brettel, unsigned char* px, size_t count) {
    for (size_t i = 0; i < count; ++i, px += 4) {
        const float rgb[3] = { DLDecode(px[0]), DLDecode(px[1]), DLDecode(px[2]) };
        const float* M;
        if (brettel) {
            const float* n = kDLBrettel[def].n;
            M = (rgb[0] * n[0] + rgb[1] * n[1] + rgb[2] * n[2]) >= 0 ? kDLBrettel[def].m1 : kDLBrettel[def].m2;
        } else {
            M = kDLVienot[def];
        }
        for (int r = 0; r < 3; ++r) px[r] = DLEncode(M[3 * r] * rgb[0] + M[3 * r + 1] * rgb[1] + M[3 * r + 2] * rgb[2]);
    }
}

using namespace cvd;

// ---- exact copies of the shader's Decode / Encode / ApplyOperator ----
static float Decode(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
static float Encode(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

static void Shade(const Operator& op, const unsigned char in[3], unsigned char out[3]) {
    float c[3] = { Decode(in[0] / 255.0f), Decode(in[1] / 255.0f), Decode(in[2] / 255.0f) };
    float side = op.n[0] * c[0] + op.n[1] * c[1] + op.n[2] * c[2];
    const float (*M)[3] = side >= 0.0f ? op.A : op.B;
    for (int r = 0; r < 3; ++r) {
        float v = M[r][0] * c[0] + M[r][1] * c[1] + M[r][2] * c[2];
        v = std::clamp(v, 0.0f, 1.0f);                       // saturate()
        out[r] = (unsigned char)std::lround(Encode(v) * 255.0f); // UNORM write rounds to nearest
    }
}

struct Stats { int maxDiff = 0; long long n = 0; long long over1 = 0; double sum = 0; };

static Stats Compare(Mode mode, DichromatModel model, int dlDef, bool brettel) {
    Operator op = BuildOperator(mode, model, 1.0f);
    const int N = 64;  // 64^3 grid incl. 0 and 255
    std::vector<unsigned char> img(size_t(N) * N * N * 4), ref;
    for (int r = 0; r < N; ++r)
        for (int g = 0; g < N; ++g)
            for (int b = 0; b < N; ++b) {
                size_t i = (size_t(r) * N * N + size_t(g) * N + b) * 4;
                img[i] = (unsigned char)(r * 255 / (N - 1));
                img[i + 1] = (unsigned char)(g * 255 / (N - 1));
                img[i + 2] = (unsigned char)(b * 255 / (N - 1));
                img[i + 3] = 255;
            }
    ref = img;
    DLSimulate(dlDef, brettel, ref.data(), size_t(N) * N * N);
    Stats s;
    for (size_t i = 0; i < img.size(); i += 4) {
        unsigned char o[3];
        Shade(op, &img[i], o);
        for (int k = 0; k < 3; ++k) {
            int d = std::abs(int(o[k]) - int(ref[i + k]));
            s.maxDiff = std::max(s.maxDiff, d);
            s.sum += d;
            s.over1 += d > 1;
            s.n++;
        }
    }
    return s;
}

static bool WritePPM(const char* path, const std::vector<unsigned char>& rgb, int w, int h) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::fwrite(rgb.data(), 1, rgb.size(), f);
    std::fclose(f);
    return true;
}

int main(int argc, char** argv) {
    int failures = 0;
    struct Case { const char* name; Mode m; DichromatModel model; int def; bool brettel; };
    const Case cases[] = {
        { "Brettel 1997  protanopia ", Mode::Protanopia, DichromatModel::Brettel1997, DLDeficiency_Protan, true },
        { "Brettel 1997  deuteranopia", Mode::Deuteranopia, DichromatModel::Brettel1997, DLDeficiency_Deutan, true },
        { "Brettel 1997  tritanopia ", Mode::Tritanopia, DichromatModel::Brettel1997, DLDeficiency_Tritan, true },
        { "Vienot 1999   protanopia ", Mode::Protanopia, DichromatModel::Vienot1999, DLDeficiency_Protan, false },
        { "Vienot 1999   deuteranopia", Mode::Deuteranopia, DichromatModel::Vienot1999, DLDeficiency_Deutan, false },
    };
    std::printf("Shader pipeline vs libDaltonLens over a 64^3 sRGB grid (262,144 colours x 3 channels)\n");
    for (const Case& c : cases) {
        Stats s = Compare(c.m, c.model, c.def, c.brettel);
        double pct = 100.0 * s.over1 / s.n;
        std::printf("  %-28s max |diff| = %d/255, mean = %.4f, >1 level: %.4f%%\n", c.name, s.maxDiff, s.sum / s.n, pct);
        // libDaltonLens truncates instead of rounding when encoding, so 1 level is expected;
        // 2 levels can occur only where its 5-digit matrices round differently.
        if (s.maxDiff > 2 || pct > 0.05) { std::printf("    FAIL\n"); ++failures; }
    }

    // ---- invariants ----
    std::printf("\nInvariants\n");
    for (int m = 0; m < int(Mode::Count); ++m)
        for (int md = 0; md < int(DichromatModel::Count); ++md) {
            Operator op = BuildOperator(Mode(m), DichromatModel(md), 0.7f);
            int worst = 0;
            for (int v = 0; v <= 255; ++v) {   // every neutral grey must stay that grey
                unsigned char in[3] = { (unsigned char)v, (unsigned char)v, (unsigned char)v }, o[3];
                Shade(op, in, o);
                for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(int(o[k]) - v));
            }
            if (worst > 1) { std::printf("  FAIL grey axis not preserved: mode %d model %d (%d)\n", m, md, worst); ++failures; }
        }
    std::printf("  grey axis preserved (<=1 level) for all modes/models: %s\n", failures ? "see above" : "yes");

    // Monochromacy produces neutral output
    for (Mode m : { Mode::Achromatopsia, Mode::BlueCone }) {
        Operator op = BuildOperator(m, DichromatModel::Brettel1997, 1.0f);
        unsigned char in[3] = { 200, 30, 90 }, o[3];
        Shade(op, in, o);
        if (o[0] != o[1] || o[1] != o[2]) { std::printf("  FAIL monochromacy not neutral\n"); ++failures; }
        unsigned char red[3] = { 255, 0, 0 }, green[3] = { 0, 255, 0 }, blue[3] = { 0, 0, 255 }, r[3], g[3], b[3];
        Shade(op, red, r); Shade(op, green, g); Shade(op, blue, b);
        std::printf("  %-24ls sRGB red -> %3d, green -> %3d, blue -> %3d   (photopic luminance would be 127, 220, 76)\n",
                    ModeName(m), r[0], g[0], b[0]);
    }

    // Machado interpolation: severity 0.55 must equal the mean of the 0.5 and 0.6 tables
    {
        Operator a = BuildOperator(Mode::Deuteranomaly, DichromatModel::Brettel1997, 0.5f);
        Operator b = BuildOperator(Mode::Deuteranomaly, DichromatModel::Brettel1997, 0.6f);
        Operator c = BuildOperator(Mode::Deuteranomaly, DichromatModel::Brettel1997, 0.55f);
        float err = 0;
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) err = std::max(err, std::fabs(c.A[r][k] - 0.5f * (a.A[r][k] + b.A[r][k])));
        std::printf("  Machado severity interpolation error: %.2e\n", err);
        if (err > 1e-6f) ++failures;
        std::printf("  Deuteranomaly 0.55 row0: %.6f %.6f %.6f\n", c.A[0][0], c.A[0][1], c.A[0][2]);
    }

    // ---- demo chart: hue strip + named colours, rendered through every mode ----
    if (argc > 1) {
        const int W = 720, H = 120;
        std::vector<unsigned char> base(size_t(W) * H * 3);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                float hue = x / float(W) * 6.0f;
                float val = y < H / 2 ? 1.0f : 0.55f;
                float sat = y < H / 2 ? 1.0f : 0.8f;
                int i = int(hue) % 6;
                float f = hue - std::floor(hue);
                float p = val * (1 - sat), q = val * (1 - sat * f), t = val * (1 - sat * (1 - f));
                float rgb[3];
                switch (i) {
                case 0: rgb[0] = val; rgb[1] = t; rgb[2] = p; break;
                case 1: rgb[0] = q; rgb[1] = val; rgb[2] = p; break;
                case 2: rgb[0] = p; rgb[1] = val; rgb[2] = t; break;
                case 3: rgb[0] = p; rgb[1] = q; rgb[2] = val; break;
                case 4: rgb[0] = t; rgb[1] = p; rgb[2] = val; break;
                default: rgb[0] = val; rgb[1] = p; rgb[2] = q; break;
                }
                for (int k = 0; k < 3; ++k) base[(size_t(y) * W + x) * 3 + k] = (unsigned char)std::lround(rgb[k] * 255);
            }
        WritePPM((std::string(argv[1]) + "/mode_input.ppm").c_str(), base, W, H);
        for (int m = 0; m < int(Mode::Count); ++m) {
            Operator op = BuildOperator(Mode(m), DichromatModel::Brettel1997, 0.6f);
            std::vector<unsigned char> out(base.size());
            for (size_t i = 0; i < base.size(); i += 3) Shade(op, &base[i], &out[i]);
            char path[512];
            std::snprintf(path, sizeof(path), "%s/mode_%d.ppm", argv[1], m);
            WritePPM(path, out, W, H);
        }
        std::printf("\nDemo strips written to %s\n", argv[1]);
    }

    std::printf("\n%s (%d failure%s)\n", failures ? "VERIFICATION FAILED" : "ALL CHECKS PASSED", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
