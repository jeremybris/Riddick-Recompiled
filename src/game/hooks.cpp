// Hooks for The Chronicles of Riddick: Escape from Butcher Bay's default.xbe. A strong definition replaces the
// recompiled function at that address.
#include "app/app.h"
#include "xdk/d3d8.h"
#include "xdk/hle.h"

// ---- Waiting for the GPU -------------------------------------------------------------------------------------------
// The engine's renderer (0x23B000..0x255000) pushes NV2A commands itself and, before it touches memory the GPU may
// still read, runs an inlined wait in ten of its functions: CDevice_KickOff, then it polls the GPU's own registers
// through the miniport's register base (device+0x934): PFIFO's DMA put and get (0x3240, 0x3244) and PGRAPH's status
// (0x400700), waits on the fence (D3D_BlockOnTime), executes wbinvd and toggles a bus register at 0xFD100410 until
// the hardware clears it. There are no such registers here and the host has drawn everything by the time it is asked,
// so config/game.toml hooks the first register read of each copy and continues after its last sfence.
X86_EXTERN_FUNC(GUEST(D3D_KickOffAndWaitForIdle));  // the host's flush

bool RiddickGpuIdle(X86Context& ctx, uint8_t* base) {
    ctx.esp -= 4;  // a return address slot for the argument-less host function to pop
    GUEST(D3D_KickOffAndWaitForIdle)(ctx, base);
    return true;  // on_true: past the wait
}

// ---- NV2A miniport -------------------------------------------------------------------------------------------------
// D3DDevice_SetTile is inlined into the renderer (0x240880, 0x240910), so the miniport's tile helpers are reached
// without passing through any API the host replaces. They write PFIFO / PGRAPH tile registers through the miniport's
// register base, which does not exist here. Tiles are a depth/colour compression aid of the console's GPU with no
// visible effect, so both succeed without doing anything.

// CMiniport::CreateTile: index in eax, miniport + six tile values on the stack (ret 0x1C), returns TRUE
X86_FUNC(sub_004BCD4F) {
    (void)base;
    kernel::Return(ctx, 1, 7);
}

// CMiniport::DestroyTile: miniport in eax, index in ebx, one stack argument (ret 4), returns TRUE
X86_FUNC(sub_004BCF3C) {
    (void)base;
    kernel::Return(ctx, 1, 1);
}

// ---- The engine's own flip -----------------------------------------------------------------------------------------
// The renderer never calls Swap. It keeps a chain of frame buffers (0x240B00 makes them, 52 bytes each with a
// D3DSurface at +0x10), ends a frame by inserting a GPU callback (0x241C00) that queues the finished buffer, and shows
// it from its vertical blank callback (0x241B70) by writing the surface's memory to the video start address register
// 0xFD600800. config/game.toml hooks both writes: the buffer now on show is at 0x55C464, and the host presents it.
bool RiddickFlip(X86Context&, uint8_t*) {
    constexpr uint32_t kShown = 0x55C464, kSurface = 0x10;
    if (uint32_t buffer = kernel::R32(kShown)) d3d::PresentSurface(buffer + kSurface);
    return true;  // on_true: past the register write
}

// ---- Interrupt code on host threads --------------------------------------------------------------------------------
// The frame buffer chain is shared by three pieces of code: the renderer takes a free buffer (0x242570, lock free on
// the pair 0x55C450/0x55C454, and spins in 0x242500 while there is none), the GPU callback queues the finished one
// (0x241C00) and the vertical blank callback shows the next and frees the one shown before (0x241B70). On the console
// the two callbacks run as interrupts: nothing of the renderer's thread runs while they do, which is all the list's
// plain writes rely on. Here they are other threads, and a buffer freed while the renderer took the last one could be
// lost from the chain. The host's D3D lock makes each atomic to the others: the GPU callback runs under it already
// (from the push buffer walk) and the blank callback's flip takes it to present, so a lock of their own would be
// taken in both orders. The spin is a wait.
#include <chrono>
#include <condition_variable>
#include <mutex>

X86_EXTERN_FUNC(sub_002F3940);  // the engine's timer object
X86_EXTERN_FUNC(sub_0002C750);  // its tick count, 64 bits in edx:eax

namespace {
std::mutex g_freed_lock;  // only for the wait below, never held with another lock
std::condition_variable g_freed;

// the engine's clock in its own unit, as 0x242500 reads it
double EngineClock(X86Context& ctx, uint8_t* base) {
    X86_PUSH32(0);
    sub_002F3940(ctx, base);
    double scale = X86_MEMF32(ctx.eax + 0x14);
    X86_PUSH32(0);
    sub_0002C750(ctx, base);
    return double(int64_t(uint64_t(ctx.edx) << 32 | ctx.eax)) * scale;
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_00241B70);
X86_FUNC(sub_00241B70) {
    {
        std::lock_guard lock(d3d::Lock());
        __imp__sub_00241B70(ctx, base);
    }
    g_freed.notify_all();
}

X86_EXTERN_FUNC(__imp__sub_00241C00);
X86_FUNC(sub_00241C00) {
    {
        std::lock_guard lock(d3d::Lock());
        __imp__sub_00241C00(ctx, base);
    }
    g_freed.notify_all();
}

// waits for a free buffer and adds the wait to the engine's idle time (0x55C4F8), as the original did around its spin
X86_FUNC(sub_00242500) {
    double before = EngineClock(ctx, base);
    {
        std::unique_lock lock(g_freed_lock);
        while (!X86_MEM32(0x55C450)) g_freed.wait_for(lock, std::chrono::milliseconds(1));
    }
    X86_MEMF64(0x55C4F8) += EngineClock(ctx, base) - before;
    ctx.esp += 4;
}

// takes a buffer: from the renderer's own list (0x55C458), else the whole free list once it has one
X86_EXTERN_FUNC(__imp__sub_00242570);
X86_FUNC(sub_00242570) {
    if (!X86_MEM32(0x55C458) && !X86_MEM32(0x55C450)) {
        ctx.esp -= 4;  // a return address for the wait to pop
        sub_00242500(ctx, base);
    }
    std::lock_guard lock(d3d::Lock());
    __imp__sub_00242570(ctx, base);
}
