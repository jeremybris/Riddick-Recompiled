#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "gpu/state.h"

// HLSL for the title's shaders and for its fixed function state, per the XDK's definitions of both
namespace gpu {

enum TexKind : uint8_t { kTexNone, kTex2D, kTex3D, kTexCube };

struct TexInfo {
    uint8_t kind = kTexNone;
    uint8_t rect = 0;    // linear texture, coordinates in texels
    uint8_t shadow = 0;  // depth texture: 1 D24, 2 D16
    uint8_t flags = 0;   // kTexWide, kTexTarget; bits 0 and 1 are a backend extension's
};
enum : uint8_t {
    kTexWide = 4,    // an upscaled target shrunk by the pass: each tap averaged over console texels
    kTexTarget = 8,  // a render target, read where the console's pixel offset puts it (DrawConstants::rtshift)
};

struct PixelKey {
    uint32_t programmable = 0;
    // combiners, straight from D3DPIXELSHADERDEF
    uint32_t count = 0, rgb_in[8] = {}, rgb_out[8] = {}, a_in[8] = {}, a_out[8] = {}, final_abcd = 0, final_efg = 0;
    uint32_t tex_modes = 0, dot_mapping = 0, input_texture = 0, compare_mode = 0;
    // fixed function stages: colorop, arg1, arg2, arg0, alphaop, arg1, arg2, arg0, result
    uint32_t ff[4][9] = {};
    TexInfo tex[4];
    uint32_t alphakill = 0;  // bit per stage
    uint32_t flat = 0, two_sided = 0;
    uint32_t proj = 0;       // fixed function: bit per stage sampled at coordinates divided by w
    uint32_t quad = 0;       // a screen quad: QuadHlsl
    uint32_t alphatest = 0;  // alpha test on: only then may the shader discard, which turns off early depth tests
    bool operator==(const PixelKey& o) const;
};

uint64_t Hash(const void* p, size_t n, uint64_t h = 1469598103934665603ull);

PixelKey MakePixelKey(const State& s, const TexInfo tex[4]);

// vertex program microcode to HLSL, regs is the bit mask of v registers the draw supplies
// decode: VertexDecode per register, 4 bits each, for elements the input assembler hands over raw
std::string VertexProgramHlsl(const std::vector<uint32_t>& program, uint16_t regs, uint64_t decode = 0);
// the program reads c-37, the viewport offset that carries the XDK's half pixel screen space offset
bool ReadsViewportOffset(const std::vector<uint32_t>& program);
// local change (Riddick port): a program that makes its position the plain way, dp4s of a vector with four constants, a
// multiply by a scale constant, then the divide by w with an offset constant added. The rows are indices into c[];
// scale_w: the multiply scales w too. A temporal upscaler takes the scene's camera from such draws.
struct PosRows {
    int row[4] = {-1, -1, -1, -1};
    int scale = -1, offset = -1;
    bool scale_w = false;
};
bool PositionRows(const std::vector<uint32_t>& program, PosRows& out);
// local change (Riddick port): a vertex program's shader (VertexProgramHlsl, ReversedDepthHlsl) that also runs the
// program with the constants of the frame before, cp[192] after c[192] in the same buffer, and hands the pixel shader
// where the vertex was then and is now: tc0 and tc1, each x w, y w, w in console pixels without the upscaler's
// offset. Empty when the source is not of that shape. VelocityPixelHlsl writes the move and the depth.
std::string VelocityVertexHlsl(const std::string& src);
std::string VelocityPixelHlsl();
// fixed function vertex state a shader is built for
struct FixedKey {
    uint32_t light = 0;    // bit 0 lighting, 1 specular, 2 local viewer, 3 normalize, then D3DMCS 2 bits each from bit 8:
                           // diffuse, specular, ambient, emissive (material when the vertex lacks that colour)
    uint32_t types = 0;    // D3DLIGHTTYPE per light, 2 bits each, 0 off
    uint32_t tex[4] = {};  // per stage: coordinate set, texgen at bit 4, D3DTTFF count at bit 8, projected bit 11, set size at bit 12
};
FixedKey MakeFixedKey(const State& s);
std::string FixedVertexHlsl(uint16_t regs, bool pretransformed, uint64_t decode = 0, const FixedKey& f = {});
std::string PixelHlsl(const PixelKey& k);
// a screen quad's vertex or pixel shader: texture coordinates as the quad was drawn, before its far edges were pulled out
std::string QuadHlsl(std::string s);
// depth stored reversed (1 at the near clip, 0 at the far one) from DrawConstants::zparams, for a vertex shader
std::string ReversedDepthHlsl(std::string s);
// the geometry shader that draws a point as its console pixel
std::string PointHlsl();

// HLSL a backend extension adds; the defaults write the console path
struct ShaderHooks {
    virtual ~ShaderHooks() = default;
    // the cbuffer line for DrawConstants::ext
    virtual std::string Constants() const;
    // float4 shadow(Texture2D<float> t, SamplerComparisonState s, float2 uv, float z, int fmt, float2 px, float2 size)
    virtual std::string Shadow() const;
    // what spreadtap scales a render target's colour by
    virtual std::string ReadScale(const TexInfo&) const { return "1"; }
    // a cube sampled along dir at stage i, empty for a plain sample
    virtual std::string Cube(const TexInfo&, int, const std::string&) const { return {}; }
    // after stage i's fetch
    virtual std::string Fetched(const TexInfo&, int) const { return {}; }
    // outc to the target, after the alpha test
    virtual std::string Output() const;
};
inline const ShaderHooks* g_shader_hooks = nullptr;
// local change (Jade Empire port): above 1, a frame is shown this much wider than it was drawn, and its 2D layer
// is moved towards the target's centre line by the factor so that it keeps its shape. DrawConstants::ext holds the
// factor and the draw's class (FillSurfaceConstants):
//   0  untextured, stage 0 reads a linear format (render target copies, movie frames) or a texture of 16 x 16
//      texels or less (a solid fill): fades, bars and post processing. 2D vertices move, except those on the left or right edge, so full width quads still cover.
//   1  any other texture in stage 0: HUD, text, menus. Every 2D vertex moves.
//   2  the viewport is narrower than the target: a camera with its own rectangle inside a 2D layout. Every
//      vertex moves, and so does the scissor that clips to the viewport (ViewportScissorRect).
// 2D is w exactly 0 or 1 after the vertex program: screen space, or an orthographic projection.
inline float g_squeeze_2d = 1.0f;
// local change (Jade Empire port): colour targets smaller than the title's back buffer (the steps of a glow chain)
// get this many times the render scale's pixels, up to the back buffer's own size. Passes that shrink a target
// already average each tap over console texels (kTexWide), so the glow keeps its width and only gains detail.
// local change (Jade Empire port): textures drawn larger than they are (the title's 640 x 480 era art on a PC
// screen) are enlarged with a Catmull-Rom filter instead of the sampler's bilinear one, which keeps edges crisper.
// Goes to the pixel shaders as DrawConstants::ext[2]; see sharptap in shaders.cpp.
inline bool g_sharp_magnify = false;
// local change (Jade Empire port): HDR output. With g_hdr set and Windows HDR on for the window's display, the
// Direct3D 12 and Vulkan renderers present an HDR10 frame made from the title's 8-bit one: decoded with a 2.2
// gamma, white shown at g_hdr_paper nits and the brightest parts raised towards g_hdr_peak nits (0: the display's
// own peak). See kSdrHdr10Hlsl. g_hdr_state and g_hdr_display_peak are what the renderer found, for a menu.
inline bool g_hdr = false;
inline uint32_t g_hdr_paper = 200;
inline uint32_t g_hdr_peak = 0;
enum : int { kHdrUnsupported, kHdrDisplayOff, kHdrOff, kHdrOn };  // renderer can't, Windows HDR off, setting off, shown
inline std::atomic<int> g_hdr_state{kHdrUnsupported};
inline std::atomic<float> g_hdr_display_peak{1000.0f};
// kSdrHdr10Hlsl's four numbers for the display's SDR white, which is what an unset g_hdr shows SDR at
inline void HdrParams(float sdr_white, float out[4]) {
    float paper = g_hdr ? float(g_hdr_paper) : sdr_white;
    float peak = g_hdr_peak ? float(g_hdr_peak) : g_hdr_display_peak.load();
    out[0] = paper;
    out[1] = g_hdr ? (peak > paper ? peak : paper) : paper;
    out[2] = g_hdr ? 1.0f : 0.0f;
    out[3] = 0;
}
inline float g_small_target_boost = 1.0f;
inline float SmallTargetBoost(uint32_t gw, uint32_t guest_w, bool depth) {
    if (depth || g_small_target_boost <= 1.0f || !gw || gw >= guest_w) return 1.0f;
    float room = float(guest_w) / float(gw);
    return g_small_target_boost < room ? g_small_target_boost : room;
}
inline bool g_reversed_depth = false;  // the renderer stores depth reversed: shadow compares turn r with it

// the constant buffer layout both stages share, register b1
struct DrawConstants {
    float surf[4];      // target width, height, 1 / depth scale, 0
    float fog[4];       // start, end, density, mode
    float fog_color[4];
    float misc[4];      // alpha ref, alpha func, shadow func, specular
    float pc[18][4];    // combiner c0 c1 per stage, then final c0 c1
    float tfactor[4];
    float texsize[4][4];  // width, height, then a uv shift only renderer copies from before rtshift set
    float bump[4][4];   // 00 01 10 11
    float bumpl[4][4];  // scale offset
    float wvp[16];      // fixed function
    float ext[4];       // a backend extension's, declared by ShaderHooks::Constants
    float spread[4][4]; // kTexWide: tap step in uv, taps per axis
    // fixed function, lit in view space
    float wv[16];
    float wvn[16];       // normals: inverse transpose of wv
    float tm[4][16];     // texture transforms
    float mat[5][4];     // material diffuse, ambient, specular, emissive, power
    float amb[4];        // D3DRS_AMBIENT
    float lt[8][7][4];   // per light: diffuse, specular, ambient, position range, direction falloff, attenuation, cos theta/2 phi/2
    float rtshift[4];    // per kTexTarget stage: host pixels its reads move along x and y, negative up and left
    float zparams[4];    // ReversedDepthHlsl: a w buffer's scale (0 for a z buffer), its far w, the polygon offset
};

}  // namespace gpu
