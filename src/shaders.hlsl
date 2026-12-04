// shaders.hlsl - CVD simulation overlay (compiled at runtime by d3dcompiler_47.dll,
// which ships with Windows 10/11).  Shader model 4.0 for maximum compatibility.
//
// Pipeline per output pixel:
//   1. pick the layout region and the source desktop pixel (1:1, no filtering;
//      the 50% quad view box-filters 2x2 texels IN LINEAR LIGHT)
//   2. decode display-encoded RGB -> linear RGB (exact sRGB EOTF or gamma 2.2)
//   3. apply the region's operator: out = (dot(n,c) >= 0 ? A : B) * c
//      - Brettel 1997: two half-plane projections chosen by the separation plane
//      - Vienot 1999 / Machado 2009 / monochromacy: A == B, n == 0
//   4. clip to the display gamut and re-encode.

cbuffer SimParams : register(b0)
{
    float4 gRowsA[12];   // region r uses rows 3r .. 3r+2 (xyz)
    float4 gRowsB[12];
    float4 gNormal[4];   // xyz: separation-plane normal in linear RGB
    int4   gLayout;      // x: layout, y: divider x (px), z: DXGI rotation, w: transfer
    int4   gSize;        // x,y: output size (desktop orientation); z,w: captured texture size
};

Texture2D<float4> gDesktop : register(t0);

// ---------------------------------------------------------------- full-screen pass
float4 VSFullscreen(uint id : SV_VertexID) : SV_Position
{
    float2 t = float2((id << 1) & 2, id & 2);          // (0,0) (2,0) (0,2)
    return float4(t * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float3 Decode(float3 c)
{
    if (gLayout.w == 1) return pow(abs(c), 2.2);
    float3 lo = c / 12.92;
    float3 hi = pow(abs((c + 0.055) / 1.055), 2.4);
    return (c <= 0.04045) ? lo : hi;
}

float3 Encode(float3 c)
{
    if (gLayout.w == 1) return pow(abs(c), 1.0 / 2.2);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(abs(c), 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? lo : hi;
}

// Desktop Duplication returns the image in scan-out orientation; map a
// desktop-oriented pixel to a texel (same convention as Microsoft's
// DesktopDuplication sample).
int2 ToTexel(int2 p)
{
    int W = gSize.x;
    int H = gSize.y;
    p = clamp(p, int2(0, 0), int2(W - 1, H - 1));
    int2 t = p;
    if (gLayout.z == 2)      t = int2(p.y, W - 1 - p.x);           // ROTATE90
    else if (gLayout.z == 3) t = int2(W - 1 - p.x, H - 1 - p.y);   // ROTATE180
    else if (gLayout.z == 4) t = int2(H - 1 - p.y, p.x);           // ROTATE270
    return clamp(t, int2(0, 0), gSize.zw - 1);
}

float3 LoadLinear(int2 p)
{
    return Decode(gDesktop.Load(int3(ToTexel(p), 0)).rgb);
}

float3 ApplyOperator(int r, float3 c)
{
    int i = r * 3;
    float3 a = float3(dot(gRowsA[i].xyz, c), dot(gRowsA[i + 1].xyz, c), dot(gRowsA[i + 2].xyz, c));
    float3 b = float3(dot(gRowsB[i].xyz, c), dot(gRowsB[i + 1].xyz, c), dot(gRowsB[i + 2].xyz, c));
    return (dot(gNormal[r].xyz, c) >= 0.0) ? a : b;
}

float4 PSMain(float4 svpos : SV_Position) : SV_Target
{
    int2 p = int2(svpos.xy);
    int W = gSize.x;
    int H = gSize.y;
    int mode = gLayout.x;
    int region = 0;
    int dist = 1 << 20;          // distance to the nearest divider line, in px
    float3 lin;

    if (mode == 4)             // quad, whole screen at 50%
    {
        int hw = W / 2, hh = H / 2;
        int rx = (p.x >= hw) ? 1 : 0;
        int ry = (p.y >= hh) ? 1 : 0;
        region = rx + 2 * ry;
        int2 s = (p - int2(rx * hw, ry * hh)) * 2;
        lin = 0.25 * (LoadLinear(s) + LoadLinear(s + int2(1, 0)) +
                      LoadLinear(s + int2(0, 1)) + LoadLinear(s + int2(1, 1)));
        dist = min(abs(p.x - hw), abs(p.y - hh));
    }
    else
    {
        int2 s = p;
        if (mode == 1)         // wipe
        {
            region = (p.x >= gLayout.y) ? 1 : 0;
            dist = abs(p.x - gLayout.y);
        }
        else if (mode == 2)    // side by side
        {
            int hw = W / 2;
            if (p.x >= hw) { region = 1; s.x -= hw; }
            dist = abs(p.x - hw);
        }
        else if (mode == 3)    // quad, top-left cloned
        {
            int hw = W / 2, hh = H / 2;
            int rx = (p.x >= hw) ? 1 : 0;
            int ry = (p.y >= hh) ? 1 : 0;
            region = rx + 2 * ry;
            s -= int2(rx * hw, ry * hh);
            dist = min(abs(p.x - hw), abs(p.y - hh));
        }
        lin = LoadLinear(s);
    }

    float3 o = Encode(saturate(ApplyOperator(region, lin)));

    if (mode != 0)
    {
        if (dist <= 1)      o = float3(1.0, 1.0, 1.0);   // 3 px white divider
        else if (dist == 2) o = float3(0.0, 0.0, 0.0);   // with a dark edge
    }
    return float4(o, 1.0);
}

// ---------------------------------------------------------------- HUD labels
cbuffer LabelParams : register(b1)
{
    float4 gRect;     // NDC: x0, y0, x1, y1
    int4   gOrigin;   // label top-left in pixels
    float4 gOpacity;  // x: opacity
};

Texture2D<float4> gLabel : register(t1);

float4 VSLabel(uint id : SV_VertexID) : SV_Position
{
    float2 t = float2(id & 1, id >> 1);                  // triangle strip quad
    return float4(lerp(gRect.x, gRect.z, t.x), lerp(gRect.y, gRect.w, t.y), 0.0, 1.0);
}

float4 PSLabel(float4 svpos : SV_Position) : SV_Target
{
    int2 t = int2(svpos.xy) - gOrigin.xy;
    return gLabel.Load(int3(t, 0)) * gOpacity.x;         // premultiplied alpha
}

// ---------------------------------------------------------------- change detection
// Some Windows builds wake AcquireNextFrame when our own (capture-excluded)
// window presents.  Counting differing pixels with an occlusion query lets the
// app drop pixel-identical frames, so an idle desktop costs no presents at all.
Texture2D<float4> gDiffA : register(t2);
Texture2D<float4> gDiffB : register(t3);

float4 PSDiff(float4 svpos : SV_Position) : SV_Target
{
    int3 p = int3(int2(svpos.xy), 0);
    float3 d = abs(gDiffA.Load(p).rgb - gDiffB.Load(p).rgb);
    if (max(d.x, max(d.y, d.z)) == 0.0) discard;
    return float4(0.0, 0.0, 0.0, 0.0);
}
