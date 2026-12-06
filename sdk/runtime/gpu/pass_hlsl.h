#pragma once

// HLSL of the renderers' own full screen passes: blits, depth copies, clears, SDR into an HDR10 swap chain
namespace gpu {

inline constexpr const char* kBlitHlsl = R"(
cbuffer B : register(b1) { float4 uvrect; float4 opts; };
Texture2D img : register(t0);
Texture2D lut : register(t1);
SamplerState ls : register(s0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uvrect.xy + t * uvrect.zw;
    return o;
}
float4 psmain(O i) : SV_Target {
    float4 c = 0;
    int n = max((int)opts.z, 1);
    float2 px = fwidth(i.uv);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) c += img.SampleLevel(ls, i.uv + px * ((float2(x, y) + 0.5) / n - 0.5), 0);
    c /= n * n;
    c.rgb *= opts.w;
    if (opts.x > 0) c.rgb = float3(lut.Sample(ps, float2(c.r, 0.5)).r, lut.Sample(ps, float2(c.g, 0.5)).g, lut.Sample(ps, float2(c.b, 0.5)).b);
    return float4(c.rgb, opts.y > 0 ? c.a : 1);
}
)";

inline constexpr const char* kDepthHlsl = R"(
Texture2D<float> img : register(t0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float psmain(O i) : SV_Depth { return img.SampleLevel(ps, i.uv, 0); }
)";

inline constexpr const char* kClearHlsl = R"(
cbuffer B : register(b1) { float4 colour; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 psmain() : SV_Target { return colour; }
)";

// the frame with the panel over it into an HDR10 swap chain. p0.z 0: as Windows shows SDR, sRGB decoded, at its SDR
// white p0.x. local change (Jade Empire port): p0.z 1 is the HDR setting. Both are decoded with a 2.2 gamma, as an
// SDR screen shows them, and white is p0.x nits; the frame's brightest parts are then raised towards p0.y nits. The
// rise goes with the fourth power of a pixel's brightness (the mean of its luminance and its largest channel), so
// mid tones stay where they were and only what was near white gets brighter. Nothing under the panel is raised.
inline constexpr const char* kSdrHdr10Hlsl = R"(
cbuffer P : register(b1) { float4 p0; };
Texture2D frame : register(t0);
Texture2D ui : register(t1);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
static const float3x3 k709To2020 = {0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956};
float3 to_linear(float3 c) {
    if (p0.z > 0) return pow(saturate(c), 2.2);
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4), step(0.04045, c));
}
float3 pq(float3 nits) {
    float3 y = pow(saturate(nits / 10000), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375);
}
float4 psmain(float4 pos : SV_Position) : SV_Target {
    int3 px = int3(pos.xy, 0);
    float3 c = frame.Load(px).rgb;
    float4 u = ui.Load(px);
    // the panel goes over the frame as it does on an SDR screen, before decoding: mixed after it, a dark
    // translucent panel lets far more of the frame through
    float3 f = to_linear(lerp(c, u.a > 0 ? u.rgb / u.a : 0, u.a));
    if (p0.z > 0) {
        float3 g = to_linear(c);
        float v = saturate(0.5 * (dot(g, float3(0.2126, 0.7152, 0.0722)) + max(g.r, max(g.g, g.b))));
        float v2 = v * v;
        f *= 1 + (p0.y / p0.x - 1) * v2 * v2 * (1 - u.a);
    }
    return float4(pq(mul(k709To2020, f) * p0.x), 1);
}
)";

// local change (Riddick port): FSR 1 (AMD FidelityFX Super Resolution 1.0), written after AMD's ffx_fsr1.h (MIT
// licence). easu: the frame of p0.xy pixels enlarged to p0.zw, each output pixel from twelve input pixels with a
// kernel turned and stretched along the edge found there. rcas: sharpening that backs off where it would ring.
inline constexpr const char* kFsrHlsl = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; };
Texture2D img : register(t0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float3 tap(int2 at) { return img.Load(int3(clamp(at, int2(0, 0), int2(p0.xy) - 1), 0)).rgb; }
float luma(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }
void edge(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {
    // A above, B left, C centre, D right, E below
    float dc = lD - lC, cb = lC - lB;
    float lenX = 1.0 / max(max(abs(dc), abs(cb)), 1e-6);
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = saturate(abs(dirX) * lenX);
    len += lenX * lenX * w;
    float ec = lE - lC, ca = lC - lA;
    float lenY = 1.0 / max(max(abs(ec), abs(ca)), 1e-6);
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = saturate(abs(dirY) * lenY);
    len += lenY * lenY * w;
}
void weigh(inout float3 aC, inout float aW, float2 off, float2 dir, float2 len, float lob, float clp, float3 c) {
    float2 v = float2(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x) * len;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0, wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 1.5625 * wB - 0.5625;
    float w = wB * wA;
    aC += c * w;
    aW += w;
}
float4 easu(float4 pos : SV_Position) : SV_Target {
    float2 pp = pos.xy * p0.xy / p0.zw - 0.5;
    float2 fp = floor(pp);
    pp -= fp;
    int2 at = int2(fp);
    //   b c
    // e f g h
    // i j k l
    //   n o
    float3 b = tap(at + int2(0, -1)), c = tap(at + int2(1, -1));
    float3 e = tap(at + int2(-1, 0)), f = tap(at), g = tap(at + int2(1, 0)), h = tap(at + int2(2, 0));
    float3 i = tap(at + int2(-1, 1)), j = tap(at + int2(0, 1)), k = tap(at + int2(1, 1)), l = tap(at + int2(2, 1));
    float3 n = tap(at + int2(0, 2)), o = tap(at + int2(1, 2));
    float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f), gL = luma(g), hL = luma(h);
    float iL = luma(i), jL = luma(j), kL = luma(k), lL = luma(l), nL = luma(n), oL = luma(o);
    float2 dir = 0;
    float len = 0;
    edge(dir, len, (1 - pp.x) * (1 - pp.y), bL, eL, fL, gL, jL);
    edge(dir, len, pp.x * (1 - pp.y), cL, fL, gL, hL, kL);
    edge(dir, len, (1 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    edge(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);
    float dirR = dot(dir, dir);
    bool zro = dirR < 1.0 / 32768.0;
    dirR = zro ? 1.0 : rsqrt(dirR);
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirR;
    len = len * 0.5;
    len *= len;
    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + (0.25 - 0.04 - 0.5) * len;
    float clp = 1.0 / lob;
    float3 lo = min(min(f, g), min(j, k)), hi = max(max(f, g), max(j, k));
    float3 aC = 0;
    float aW = 0;
    weigh(aC, aW, float2(0, -1) - pp, dir, len2, lob, clp, b);
    weigh(aC, aW, float2(1, -1) - pp, dir, len2, lob, clp, c);
    weigh(aC, aW, float2(-1, 1) - pp, dir, len2, lob, clp, i);
    weigh(aC, aW, float2(0, 1) - pp, dir, len2, lob, clp, j);
    weigh(aC, aW, float2(0, 0) - pp, dir, len2, lob, clp, f);
    weigh(aC, aW, float2(-1, 0) - pp, dir, len2, lob, clp, e);
    weigh(aC, aW, float2(1, 1) - pp, dir, len2, lob, clp, k);
    weigh(aC, aW, float2(2, 1) - pp, dir, len2, lob, clp, l);
    weigh(aC, aW, float2(2, 0) - pp, dir, len2, lob, clp, h);
    weigh(aC, aW, float2(1, 0) - pp, dir, len2, lob, clp, g);
    weigh(aC, aW, float2(1, 2) - pp, dir, len2, lob, clp, o);
    weigh(aC, aW, float2(0, 2) - pp, dir, len2, lob, clp, n);
    return float4(min(hi, max(lo, aC / aW)), 1);
}
float3 at_out(int2 at) { return img.Load(int3(clamp(at, int2(0, 0), int2(p0.zw) - 1), 0)).rgb; }
float4 rcas(float4 pos : SV_Position) : SV_Target {
    int2 at = int2(pos.xy);
    //   b
    // d e f
    //   h
    float3 b = at_out(at + int2(0, -1)), d = at_out(at + int2(-1, 0)), e = at_out(at);
    float3 f = at_out(at + int2(1, 0)), h = at_out(at + int2(0, 1));
    float3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h));
    float3 hit_lo = min(lo, e) / max(4.0 * hi, 1e-5);
    float3 hit_hi = (1.0 - max(hi, e)) / min(4.0 * lo - 4.0, -1e-5);
    float3 lobe3 = max(-hit_lo, hit_hi);
    float lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * p1.x;
    return float4((lobe * (b + d + h + f) + e) / (4.0 * lobe + 1.0), 1);
}
)";

// local change (Riddick port): the passes around XeSS (gpu::g_upscaler 2).
//   lin      the scene, as the title drew it, in linear light for the upscaler
//   mv       where each pixel of the scene was a frame ago, from the depth buffer and the camera of both frames.
//            p0 input w,h, console w,h; p1 jitter in console pixels, mode (0 z buffer, 1 w buffer, 2 none), depth
//            units; p2 the w buffer's scale and far w, then 1 when t1 holds the moves draws wrote (console
//            pixels, and their depth); r0..r3 take (x, y, z, 1) or (x w, y w, w, 1) of this frame
//            to the last one's x w, y w, -, w
//   compose  the upscaled scene with what the title drew over it afterwards: the finished frame minus the scene
//            as it was upscaled, added to the result where the two are close (blended overlays) and shown as it
//            is where they are far apart (opaque HUD, text, a fade). p0 input w,h, output w,h
inline constexpr const char* kXessHlsl = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; float4 p2; float4 r0; float4 r1; float4 r2; float4 r3; };
Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 lin(float4 pos : SV_Position) : SV_Target {
    return float4(pow(t0.Load(int3(pos.xy, 0)).rgb, 2.2), 1);
}
float4 mv(float4 pos : SV_Position) : SV_Target {
    float d = t0.Load(int3(pos.xy, 0)).r;
    // what drew the pixel wrote its own move (p2.z set), with its depth to tell it from what covered it later
    float4 own = t1.Load(int3(pos.xy, 0));
    if (p2.z != 0 && abs(own.z - d) <= 0.002 * abs(d) + 1e-7) {
        float2 moved = own.xy * p0.xy / p0.zw;
        if (all(abs(moved) < p0.xy)) return float4(moved, 0, 0);
    }
    if (p1.z == 2) return 0;
    float2 s = pos.xy * p0.zw / p0.xy - p1.xy;
    float4 h;
    if (p1.z == 0) {
        h = float4(s, (1 - d) * p1.w, 1);
    } else {
        float w = p2.y / (d / p2.x + 1);
        h = float4(s * w, w, 1);
    }
    float3 q = float3(dot(r0, h), dot(r1, h), dot(r3, h));
    if (!(abs(q.z) > 1e-12)) return 0;
    float2 m = (q.xy / q.z - s) * p0.xy / p0.zw;
    if (!all(abs(m) < p0.xy)) return 0;
    return float4(m, 0, 0);
}
float3 tap(Texture2D t, int2 at, bool linear_light) {
    float3 c = t.Load(int3(clamp(at, int2(0, 0), int2(p0.xy) - 1), 0)).rgb;
    return linear_light ? pow(saturate(c), 1 / 2.2) : c;
}
float3 bil(Texture2D t, float2 uv, bool linear_light) {
    float2 q = uv * p0.xy - 0.5;
    int2 i = int2(floor(q));
    float2 f = q - floor(q);
    float3 a = lerp(tap(t, i, linear_light), tap(t, i + int2(1, 0), linear_light), f.x);
    float3 b = lerp(tap(t, i + int2(0, 1), linear_light), tap(t, i + int2(1, 1), linear_light), f.x);
    return lerp(a, b, f.y);
}
float4 compose(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy / p0.zw;
    float3 up = pow(saturate(t0.Load(int3(pos.xy, 0)).rgb), 1 / 2.2);
    float3 frame = bil(t1, uv, false);
    float3 over = frame - bil(t2, uv, true);
    float far = max(abs(over.r), max(abs(over.g), abs(over.b)));
    if (p1.x == 1) return float4(up, 1);
    if (p1.x == 2) return float4(abs(over) * 4, 1);
    return float4(lerp(saturate(up + over), frame, saturate((far - 0.03) * 6)), 1);
}
)";

}  // namespace gpu
