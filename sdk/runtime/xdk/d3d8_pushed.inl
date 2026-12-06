// local change (Riddick port): the 3D object's methods as a title pushes them itself.
//
// Butcher Bay's renderer does not call the library to draw: it writes the GPU's commands into the push buffer, the
// vertex arrays, textures, targets, combiners, clears and indexed draws alike. This turns that register state into the
// API state the renderers take (gpu::State) and draws from it. Included inside d3d8.cpp's unnamed namespace.

namespace pushed {

uint32_t reg[0x800];  // last value of each method, by method / 4
bool target_dirty = false, vertex_dirty = true, texture_dirty[4] = {true, true, true, true}, combiner_dirty = true;
bool seen = false;        // the title pushed a surface: its targets are the registers'
uint32_t prim = 0;        // open begin
std::vector<uint16_t> elements;
std::vector<std::pair<uint32_t, uint32_t>> ranges;  // draw arrays: start, count
uint32_t load_slot = 0, load_word = 0;
uint32_t stream_header[16];
uint64_t draws = 0;

uint32_t R(uint32_t method) { return reg[method >> 2]; }

// a resource header for memory the registers name, one per distinct description
uint32_t Header(uint32_t common, uint32_t data, uint32_t format, uint32_t size) {
    static std::map<std::array<uint32_t, 4>, uint32_t> made;
    uint32_t& h = made[{common, data, format, size}];
    if (!h) {
        h = mem::AllocSystem(24);
        W32(h, common);
        W32(h + 4, data);
        W32(h + 8, 0);
        W32(h + 12, format);
        W32(h + 16, size);
        W32(h + 20, 0);
    }
    return h;
}

uint32_t LinearSize(uint32_t w, uint32_t h, uint32_t pitch) {
    return ((w - 1) & 0xFFF) | ((h - 1) & 0xFFF) << 12 | ((std::max<uint32_t>(pitch, 64) / 64 - 1) & 0xFF) << 24;
}

// set surface: clip 0x200 and 0x204, format 0x208, pitches 0x20C, colour and depth offsets 0x210 and 0x214.
// The clip is a rectangle inside the surface, not its size: the title narrows it for parts of the HUD (the health
// boxes are drawn through a 500x50 one) and no register holds the size itself. So a surface is as large as the
// largest clip seen from its origin while its pitch stays the same, and a smaller clip is the viewport on it.
struct KnownSurface {
    uint32_t pitch, w, h;
};
std::unordered_map<uint32_t, KnownSurface> known_surfaces;

void ApplyTarget() {
    if (!target_dirty) return;
    target_dirty = false;
    uint32_t x = R(0x200) & 0xFFFF, y = R(0x204) & 0xFFFF, w = R(0x200) >> 16, h = R(0x204) >> 16, format = R(0x208);
    if (!w || !h || !R(0x20C)) return;
    static const uint8_t kColor[16] = {0, 0x10, 0x10, 0x11, 0x1E, 0x1E, 0x1E, 0x1E, 0x12, 0, 0, 0, 0, 0, 0, 0};
    uint32_t color = kColor[format & 15], zeta = format >> 4 & 15;
    uint32_t zformat = zeta == 1 ? 0x30 : 0x2E;  // LIN_D16, LIN_D24S8
    uint32_t address = (color ? R(0x210) : R(0x214)) & 0x7FFFFFFF, pitch = color ? R(0x20C) & 0xFFFF : R(0x20C) >> 16;
    KnownSurface& known = known_surfaces[address];
    if (known.pitch != pitch) known = {pitch, 0, 0};
    known.w = std::max(known.w, x + w);
    known.h = std::max(known.h, y + h);
    // the memory holds the samples: the clip is in pixels, multisampling widens or doubles it
    uint32_t aa = format >> 12 & 15, sx = aa ? 2 : 1, sy = aa == 2 ? 2 : 1;
    uint32_t mw = known.w * sx, mh = known.h * sy;
    gpu::Surface rt, zs;
    if (color) rt = SurfaceOf(Header(0x00050001, R(0x210) & 0x7FFFFFFF, 0x00010029 | color << 8, LinearSize(mw, mh, R(0x20C) & 0xFFFF)));
    if (zeta) zs = SurfaceOf(Header(0x00050001, R(0x214) & 0x7FFFFFFF, 0x00010029 | zformat << 8, LinearSize(mw, mh, R(0x20C) >> 16)));
    g_state.rt = rt;
    g_state.zs = zs;
    g_state.viewport = {x * sx, y * sy, w * sx, h * sy, 0.0f, 1.0f};
    g_state.zscale = ZScale(g_state.zs);
    LOG_FIRST(12, "d3d: pushed target %ux%u format %08X colour %08X depth %08X pitch %08X", w, h, format, R(0x210), R(0x214), R(0x20C));
}

// a stage's registers from 0x1B00, 0x40 apart: offset, format, address, control 0, control 1, filter, -, image rect
void ApplyTexture(uint32_t stage) {
    if (!texture_dirty[stage]) return;
    texture_dirty[stage] = false;
    uint32_t base = 0x1B00 + stage * 0x40;
    uint32_t format = R(base + 4), control = R(base + 0xC), filter = R(base + 0x14), address = R(base + 8);
    auto& t = g_state.tss[stage];
    if (!(control & 0x40000000)) {
        g_state.textures[stage] = 0;
        g_state.palettes[stage] = 0;
        return;
    }
    uint32_t code = format >> 8 & 0xFF, size = 0;
    const gpu::FormatInfo& info = gpu::Format(code);
    if (!info.swizzled && !info.compressed) size = LinearSize(R(base + 0x1C) >> 16, R(base + 0x1C) & 0xFFFF, R(base + 0x10) >> 16);
    g_state.textures[stage] = Header(0x00040001, R(base) & 0x7FFFFFFF, format, size);
    // the palette register (+0x20): size code in bits 2 and 3, the colours' offset from bit 6
    uint32_t palette = R(base + 0x20);
    g_state.palettes[stage] = code == 0x0B ? Header(0x00030001 | (palette >> 2 & 3) << 30, palette & 0x7FFFFFC0, 0, 0) : 0;
    t[gpu::kTssAddressU] = address & 0xF;
    t[gpu::kTssAddressV] = address >> 8 & 0xF;
    t[gpu::kTssAddressW] = address >> 16 & 0xF;
    // min: 1 point, 2 linear, then with mip levels point/point, linear/point, point/linear, linear/linear
    static const uint8_t kMin[8] = {1, 1, 2, 1, 2, 1, 2, 2}, kMip[8] = {0, 0, 0, 1, 1, 2, 2, 0};
    uint32_t min = filter >> 16 & 7, mag = filter >> 24 & 15;
    t[gpu::kTssMinFilter] = kMin[min];
    t[gpu::kTssMipFilter] = kMip[min];
    t[gpu::kTssMagFilter] = mag == 1 ? 1 : 2;
    float bias = float(int32_t(filter << 19) >> 19) / 256.0f;
    std::memcpy(&t[gpu::kTssMipLodBias], &bias, 4);
    t[gpu::kTssMaxMipLevel] = (control >> 18 & 0xFFF) >> 8;
    t[gpu::kTssMaxAnisotropy] = 1u << (control >> 4 & 3);
    t[gpu::kTssAlphaKill] = control & 4 ? 4 : 0;
    t[gpu::kTssColorKeyOp] = control & 3;
    t[gpu::kTssBorderColor] = R(base + 0x24);
    for (uint32_t k = 0; k < 6; k++) t[gpu::kTssBumpEnvMat00 + k] = R(base + 0x28 + k * 4);
}

// the combiner registers as the pixel shader definition they would have been set from
void ApplyCombiners() {
    if (!combiner_dirty) return;
    combiner_dirty = false;
    static std::map<uint64_t, std::shared_ptr<gpu::PixelShader>> made;
    gpu::PixelShader ps;
    uint32_t* d = ps.def;
    for (int i = 0; i < 8; i++) {
        d[0 + i] = R(gpu::kMPsAlphaInputs + i * 4);
        d[10 + i] = R(gpu::kMPsConstant0 + i * 4);
        d[18 + i] = R(gpu::kMPsConstant1 + i * 4);
        d[26 + i] = R(gpu::kMPsAlphaOutputs + i * 4);
        d[34 + i] = R(gpu::kMPsRgbInputs + i * 4);
        d[45 + i] = R(gpu::kMPsRgbOutputs + i * 4);
    }
    d[8] = R(gpu::kMPsFinalAbcd);
    d[9] = R(gpu::kMPsFinalEfgh);
    d[42] = R(gpu::kMPsCompareMode);
    d[43] = R(gpu::kMPsFinalConstant0);
    d[44] = R(gpu::kMPsFinalConstant1);
    d[53] = R(gpu::kMPsCombinerCount);
    d[54] = R(0x1E70);
    d[55] = R(gpu::kMPsDotMapping);
    d[56] = R(gpu::kMPsInputTexture);
    // one object per program: the constants are read from the registers at the draw, not from the definition
    uint32_t shape[sizeof(ps.def) / 4];
    std::memcpy(shape, d, sizeof(shape));
    for (int i = 10; i < 26; i++) shape[i] = 0;
    shape[43] = shape[44] = 0;
    uint64_t key = gpu::Hash(shape, sizeof(shape));
    auto& kept = made[key];
    if (!kept) {
        ps.handle = 0x50000000 + uint32_t(made.size());
        std::memcpy(ps.def, shape, sizeof(shape));
        kept = std::make_shared<gpu::PixelShader>(ps);
    }
    g_state.ps = kept;
    g_state.rs[gpu::kRsPsTextureModes] = R(0x1E70);
}

// vertex arrays: an offset (0x1720) and a format (0x1760) per input register; the format is the declaration's type
// in its low byte and the stride above it. Each register reads a stream of its own.
void ApplyVertices() {
    static uint32_t writes = 0;
    if (!vertex_dirty && writes == g_program_writes) return;
    vertex_dirty = false;
    writes = g_program_writes;
    gpu::VertexShader vs;
    vs.program = ProgramAt(R(0x1EA0));
    vs.program_type = kVertexProgramType;
    for (uint32_t r = 0; r < 16; r++) {
        uint32_t format = R(0x1760 + r * 4), type = format & 0xFF, stride = format >> 8 & 0xFF;
        if (!(type >> 4)) {  // no components: the register is not fed
            g_state.streams[r] = {};
            continue;
        }
        uint32_t& h = stream_header[r];
        if (!h) {
            h = mem::AllocSystem(24);
            std::memset(HostPtr(h), 0, 24);
            W32(h, 1);  // a vertex buffer, one reference
        }
        W32(h + 4, R(0x1720 + r * 4) & 0x7FFFFFFF);
        vs.inputs[r] = {int(r), 0, type};
        vs.stream_stride[r] = stride;
        g_state.streams[r] = {h, stride};
    }
    uint64_t key = gpu::Hash(vs.program.data(), vs.program.size() * 4);
    key = gpu::Hash(vs.inputs.data(), sizeof(vs.inputs), key);
    key = gpu::Hash(vs.stream_stride.data(), sizeof(vs.stream_stride), key);
    auto& kept = g_selected[key];
    if (!kept) kept = std::make_shared<gpu::VertexShader>(std::move(vs));
    g_state.vs = kept;
    g_state.vs_handle = 1;
}

// The renderers read vertex memory on a thread of their own, after the title has gone on. The console's GPU is not far
// behind either, but the title knows how far and reuses its dynamic vertex memory (HUD, text, effects) in step with
// it, which the host cannot honour. So a draw's vertices are copied when it is recorded, into a ring whose halves
// are written again only once the draws that read them are done; the streams point at the copy and the indices are
// counted from its first vertex. A draw too large for that is static geometry and is read in place.
constexpr uint32_t kVertexRing = 32u << 20, kVertexHalf = kVertexRing / 2, kCopiedDraw = 512u << 10;
uint32_t vertex_ring = 0, vertex_pos = 0, vertex_fence[2] = {};

uint32_t RingRoom(uint32_t bytes) {
    if (!vertex_ring) vertex_ring = mem::AllocContiguous(kVertexRing, 0, 0xFFFFFFFF, 0x1000);
    uint32_t room = (bytes + 63) & ~63u;
    uint32_t pos = vertex_pos + room > kVertexRing ? 0 : vertex_pos;
    uint32_t from = vertex_pos ? (vertex_pos - 1) / kVertexHalf : 1, to = (pos + room - 1) / kVertexHalf;
    if (to != from) {
        vertex_fence[from] = g_backend->Fence();
        g_backend->WaitFence(vertex_fence[to]);
    }
    vertex_pos = pos + room;
    return vertex_ring + pos;
}

void PlaceVertices() {
    uint32_t lo = 0xFFFFFFFF, hi = 0;
    for (uint16_t e : elements) lo = std::min<uint32_t>(lo, e), hi = std::max<uint32_t>(hi, e);
    for (auto [start, count] : ranges) lo = std::min(lo, start), hi = std::max(hi, start + count - 1);
    // registers of one interleaved buffer share a copy: same stride, addresses within a vertex of each other
    struct Group {
        uint32_t stride, base, top;
    } groups[16];
    uint32_t count = 0, of[16] = {}, address[16] = {}, total = 0;
    for (uint32_t r = 0; r < 16; r++) {
        if (!g_state.streams[r].vb) continue;
        uint32_t stride = R(0x1760 + r * 4) >> 8 & 0xFF, a = R(0x1720 + r * 4) & 0x7FFFFFFF;
        address[r] = a;
        uint32_t g = 0;
        for (; g < count; g++) {
            Group& x = groups[g];
            if (x.stride == stride && stride && a + stride > x.base && a < x.base + stride) break;
        }
        if (g == count) groups[count++] = {stride, a, a};
        groups[g].base = std::min(groups[g].base, a);
        groups[g].top = std::max(groups[g].top, a);
        of[r] = g;
    }
    uint32_t bytes[16], copy[16] = {};
    for (uint32_t g = 0; g < count; g++) {
        // a stride of 0 is one value for every vertex; the tail covers the group's last element
        bytes[g] = (groups[g].stride ? (hi - lo + 1) * groups[g].stride : 0) + (groups[g].top - groups[g].base) + 16;
        total += bytes[g];
    }
    bool copied = lo <= hi && total <= kCopiedDraw;
    if (copied) {
        for (uint32_t g = 0; g < count; g++) {
            uint32_t from = mem::VirtualFromPhysical(groups[g].base) + lo * groups[g].stride;
            if (!mem::IsCommitted(from) || !mem::IsCommitted(from + bytes[g] - 1)) {
                copied = false;
                break;
            }
        }
    }
    if (copied) {
        for (uint32_t g = 0; g < count; g++) {
            copy[g] = RingRoom(bytes[g]);
            std::memcpy(HostPtr(copy[g]), HostPtr(mem::VirtualFromPhysical(groups[g].base) + lo * groups[g].stride), bytes[g]);
        }
        for (uint16_t& e : elements) e = uint16_t(e - lo);
        for (auto& range : ranges) range.first -= lo;
    }
    for (uint32_t r = 0; r < 16; r++) {
        if (!g_state.streams[r].vb) continue;
        uint32_t at = copied ? mem::PhysicalFromVirtual(copy[of[r]]) + (address[r] - groups[of[r]].base) : address[r];
        W32(stream_header[r] + 4, at);
    }
}

void ApplyState() {
    ApplyTarget();
    for (uint32_t s = 0; s < 4; s++) ApplyTexture(s);
    ApplyCombiners();
    g_state.base_vertex = 0;
}

void Clear(uint32_t what) {
    if (!g_backend || !seen) return;
    ApplyTarget();
    uint32_t zs = R(0x1D8C), x = R(0x1D98), y = R(0x1D9C);
    bool d16 = g_state.zscale < 70000.0f;
    float z = d16 ? float(zs & 0xFFFF) / 65535.0f : float(zs >> 8) / 16777215.0f;
    int32_t rect[4] = {int32_t(x & 0xFFFF), int32_t(y & 0xFFFF), int32_t(x >> 16) + 1, int32_t(y >> 16) + 1};
    g_backend->Clear(g_state, 1, reinterpret_cast<const uint8_t*>(rect), what & 0xF3, R(0x1D90), z, d16 ? 0 : zs & 0xFF);
}

// the end of a begin: the elements or array ranges given since are drawn
bool Draw() {
    if (elements.empty() && ranges.empty()) return false;
    // the execution mode (0x1E94) is the library's to set, which the host does for it: the program memory is what
    // a draw runs
    if (g_backend && seen) {
        ApplyState();
        ApplyVertices();
        draws++;
        PlaceVertices();
        if (!elements.empty()) {
            g_backend->Draw(g_state, prim, 0, uint32_t(elements.size()), reinterpret_cast<const uint8_t*>(elements.data()));
        } else {
            for (auto [start, count] : ranges) g_backend->Draw(g_state, prim, start, count, nullptr);
        }
    }
    elements.clear();
    ranges.clear();
    g_im_prim = 0;
    return true;
}

// one method of the 3D object; true when it was a draw's and the immediate mode reader should not see it
bool Method(uint32_t m, uint32_t v) {
    reg[m >> 2] = v;
    if (m >= 0x200 && m <= 0x214) {
        target_dirty = true;
        seen = true;
    } else if (m >= 0x1720 && m < 0x17A0) {
        vertex_dirty = true;
    } else if (m >= 0x1B00 && m < 0x1C00) {
        texture_dirty[(m - 0x1B00) >> 6] = true;
    } else if ((m >= 0x260 && m < 0x290) || (m >= 0xAA0 && m < 0xAE0) || (m >= 0x1E40 && m < 0x1E7C) || m == 0x17F8) {
        combiner_dirty = true;
    }
    switch (m) {
        case 0x17FC:
            if (v) {
                prim = v;
                elements.clear();
                ranges.clear();
                return false;  // the immediate mode reader opens too: vertex data may follow instead
            }
            return Draw();
        case 0x1800:
            elements.push_back(uint16_t(v));
            elements.push_back(uint16_t(v >> 16));
            return true;
        case 0x1808:
            elements.push_back(uint16_t(v));
            return true;
        case 0x1810:
            ranges.push_back({v & 0xFFFFFF, (v >> 24) + 1});
            return true;
        case 0x1818:
            LOG_FIRST(1, "d3d: pushed inline vertex arrays are not drawn");
            return true;
        case 0x1D94:
            Clear(v);
            return true;
        case 0x1E9C:
            load_slot = v;
            load_word = 0;
            return true;
        case 0x1EA0:
            vertex_dirty = true;
            return true;
        // complex render states, as the library's setters would have left them
        case 0x30C: g_state.rs[gpu::kRsZEnable] = v ? 1 : 0; return true;
        case 0x32C: g_state.rs[gpu::kRsStencilEnable] = v; return true;
        case 0x370: g_state.rs[gpu::kRsStencilFail] = v; return true;
        case 0x38C: g_state.rs[gpu::kRsFillMode] = v; return true;
        case 0x3B8: g_state.rs[gpu::kRsSpecularEnable] = v; return true;
        case 0x2A4: g_state.rs[gpu::kRsFogEnable] = v; return true;
        case 0x2A8: g_state.rs[gpu::kRsFogColor] = (v & 0xFF00FF00) | (v >> 16 & 0xFF) | (v & 0xFF) << 16; return true;
        case 0x308:
        case 0x39C:
        case 0x3A0: {
            // the winding culled: the front face's when front faces are, the other one's when back faces are
            uint32_t front = R(0x3A0) == 0x901 ? 0x901 : 0x900, back = front ^ 1;
            g_state.rs[gpu::kRsCullMode] = !R(0x308) ? 0 : R(0x39C) == 0x404 ? front : back;
            return true;
        }
    }
    if (m >= 0xB00 && m < 0xB80) {  // vertex program instructions, four dwords each, from the load slot on
        if (load_slot < kProgramSlots) g_program_memory[load_slot * kInstructionDwords + load_word] = v;
        if (++load_word == kInstructionDwords) {
            load_word = 0;
            load_slot++;
        }
        vertex_dirty = true;
        return true;
    }
    // the rest is state the renderers read by method
    if (m < 0xB00 || (m >= 0xC00 && m < 0x1700) || (m >= 0x1D00 && m < 0x1E80)) SetSimple(m, v);
    return false;
}

}  // namespace pushed
