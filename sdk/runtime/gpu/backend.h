#pragma once
#include <atomic>
#include <cstdint>
#include <memory>

#include "app/app.h"
#include "gpu/state.h"

namespace gpu {

// D3DCLEAR flags as the XDK defines them
enum : uint32_t {
    kClearTarget = 0xF0,  // ARGB channels
    kClearZ = 0x01,
    kClearStencil = 0x02,
};

class Backend {
public:
    virtual ~Backend() = default;
    // the title's back buffer size, the output window may differ
    virtual bool Init(uint32_t width, uint32_t height) = 0;
    // rects: count D3DRECTs (4 x int32), null for the whole viewport
    virtual void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
                       uint32_t stencil) = 0;
    // indices: the title's 16 bit indices, null for non indexed draws, then start is the first vertex
    virtual void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) = 0;
    // src_kx, src_ky: the source's guest pixels per pixel of its image, above 1 where the console's frame buffer is
    // multisampled or drawn scaled down
    virtual void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects_va,
                      uint32_t dst_points_va, float src_kx, float src_ky) = 0;
    virtual void Present(const Surface& front) = 0;
    // the CPU is about to touch this resource's memory: write GPU results back first
    // local change (Jade Empire port): size is the bytes of the resource the title has at that address now, 0 when
    // unknown. A target remembered for the address that is larger than that is one the title freed, with something
    // smaller in its place: writing it back would run over whatever follows (ReadBackFits).
    virtual void Sync(uint32_t data_va, uint32_t size) = 0;
    // a lock that does not wait for the GPU (NOOVERWRITE): a result a frame or two old is what the console gives too
    virtual void SyncLate(uint32_t data_va, uint32_t size) = 0;
    // SyncLate in two for the render thread: DeliverLate (any thread) writes the newest finished copy to guest memory,
    // false when there is none recent; RecordLate (in order with the draws) starts a copy for a later lock
    virtual bool DeliverLate(uint32_t, uint32_t) { return false; }
    virtual void RecordLate(uint32_t) {}
    virtual void Flush() = 0;
    virtual void SetGamma(const uint8_t* ramp /*3 x 256*/) = 0;
    // visibility tests: draws count passing pixels while simple[kMCountEnable / 4] is set, ClearReport zeroes the
    // count, GetReport writes it to a 16 byte report once the GPU is past those draws; without them it stays pending
    virtual void ClearReport() {}
    virtual void GetReport(uint32_t /*report*/) {}

    // the XDK's fences and busy checks against the render thread; a backend that draws at once is never behind
    virtual uint32_t Fence() { return ++fence_; }
    virtual bool FencePending(uint32_t) { return false; }
    virtual void WaitFence(uint32_t) {}
    virtual bool Busy(uint32_t /*resource*/) { return false; }
    virtual void WaitResource(uint32_t /*resource*/) {}
    // until the GPU has drawn present number n, counted from 0; any thread
    virtual void WaitGpuFrame(uint64_t /*n*/) {}
    // the GPU was removed, hung or reset: nothing drawn shows again; any thread
    virtual bool Lost() { return false; }

private:
    uint32_t fence_ = 0;
};

std::unique_ptr<Backend> CreateBackend();  // Direct3D 12
std::unique_ptr<Backend> CreateD3D11Backend();
std::unique_ptr<Backend> CreateVulkanBackend();
// a feature level 11_0 device on the hardware adapter the Direct3D 12 renderer uses
bool D3D12Supported();
// a Vulkan 1.3 device with what the Vulkan renderer needs
bool VulkanSupported();
// the renderer a setting gets: always Direct3D 12 with an extension, which is written for it
app::Renderer Renderer(app::Renderer setting);
std::unique_ptr<Backend> CreateRenderer(app::Renderer setting);  // Renderer(setting)'s backend
// the same backend driven from a thread of its own: calls return once recorded
std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner);
// as above; a present that finds the setting naming another renderer swaps inner for it, and one that fails to
// start or loses the GPU gives way to the first of the others that starts. renderer: inner's
std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner, app::Renderer renderer);

// perf diagnostic: the title's thread recording for the render thread, and waiting on it
inline std::atomic<uint64_t> g_perf_capture_ns{0}, g_perf_wait_ns{0}, g_perf_waits{0};
inline std::atomic<uint64_t> g_perf_wait_kind_ns[6];  // read-back, resource, fence, flush, copy, next frame
inline std::atomic<uint64_t> g_perf_sync_late{0}, g_perf_sync_block{0};  // read-backs the title waited for, by cause

// local change (Riddick port): shaders never seen before are compiled off the render thread, their draws left out
// until they are ready (d3d12 only); off: the frame waits for them
inline bool g_async_shaders = true;

// local change (Riddick port): how a frame drawn smaller than the screen is enlarged. 0: the plain filter. 1: FSR 1,
// AMD's FidelityFX Super Resolution 1.0, an edge adaptive upscale (EASU) and a sharpening pass (RCAS); d3d12 only.
// 2: XeSS, Intel's temporal super resolution (libxess.dll beside the executable): the 3D scene is drawn with a
// sub-pixel offset that changes every frame and XeSS builds the frame at the screen's size from several of them,
// with motion taken from the camera and the depth buffer; what the title draws over the scene (HUD, text, fades) is
// laid over the result. Also smooths edges when the frame is drawn at the screen's size. d3d12 only.
inline uint32_t g_upscaler = 0;
constexpr uint32_t kUpscalerFsr1 = 1;
constexpr uint32_t kUpscalerXess = 2;
// with an upscaler on, its preset sets the size the frame is drawn at, in place of the render scale: 0 Performance,
// 1 Balanced, 2 Quality, 3 the size shown (XeSS then only smooths edges, FSR has nothing to do). The factors are
// each upscaler's own: the frame is shown this many times larger than drawn, along each side.
inline uint32_t g_upscale_preset = 2;
inline float UpscaleFactor(uint32_t upscaler, uint32_t preset) {
    static constexpr float kFsr[4] = {2.0f, 1.7f, 1.5f, 1.0f}, kXess[4] = {2.3f, 2.0f, 1.7f, 1.0f};
    return (upscaler == kUpscalerXess ? kXess : kFsr)[preset < 4 ? preset : 2];
}
// what the renderer made of the XeSS setting, for a menu: 0 not tried, 1 running, 2 unavailable (no libxess.dll, or
// the GPU or driver refused), 3 idle: the frame is drawn larger than it is shown
inline std::atomic<int> g_xess_state{0};

// local change (Riddick port): frames the title has shown, for the watch on a game that stands still (app/main.cpp)
inline std::atomic<uint64_t> g_frames_presented{0};

// F3: save the next frame, every draw and target, under diag::CaptureDir
inline std::atomic<bool> g_capture{false};

}  // namespace gpu
