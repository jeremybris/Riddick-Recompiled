#include "app/app.h"
#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "core/input.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <string>

namespace kernel {
extern bool (*g_hide_file)(const std::string& name);  // sdk/runtime/kernel/files.cpp
}

// skip_intro in settings.toml (on by default): the four logo videos played before the title screen are skipped the
// way a player skips them, with START. (Hiding the files does not work: the game then waits for a video for ever.)
// The file layer tells when the game opens one; the pad then holds START for a moment.
bool g_skip_intro = true;
// widescreen in settings.toml: 0 as the display is (16:9 on one 3:2 or wider), 1 always 4:3, 2 always 16:9. Read by
// the game when it starts, so a change takes a restart.
uint32_t g_widescreen_setting = 0;
uint32_t g_fov = 80;  // the view's field of view in degrees (recomp_menu.cpp)
void RiddickRecompMenuInit();
void RiddickProfileInit();  // src/game/recomp_menu.cpp: the Recomp page of the game's Options menu
static std::atomic<long long> g_intro_opened{0};  // steady clock milliseconds, 0 for none

static long long NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

static bool SeeIntroVideo(const std::string& name) {
    if (!g_skip_intro) return false;
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    for (const char* video : {"content/videos/vug_new.xmv", "content/videos/universal_ntsc.xmv",
                              "content/videos/universal_pal.xmv", "content/videos/tigon.xmv", "content/videos/sbz.xmv"}) {
        std::string tail = video;
        std::replace(tail.begin(), tail.end(), '/', char(92));
        if (lower.size() >= tail.size() && lower.compare(lower.size() - tail.size(), std::string::npos, tail) == 0)
            g_intro_opened = NowMs();
    }
    return false;  // never hidden
}

void RiddickPadInput(int port, input::Pad& pad);  // pad_input.cpp: keyboard as port 0, scripted pad

static void PadInput(int port, input::Pad& pad) {
    RiddickPadInput(port, pad);
    constexpr long long kPressAfterMs = 250, kHoldMs = 250;
    constexpr uint16_t kStart = 16;
    long long opened = g_intro_opened, since = NowMs() - opened;
    if (port == 0 && opened && since >= kPressAfterMs && since < kPressAfterMs + kHoldMs) {
        pad.connected = true;
        pad.buttons |= kStart;
    }
}


// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"The Chronicles of Riddick: Escape from Butcher Bay",               // window and splash
    .short_title = L"Riddick",               // message boxes
    .name = L"Riddick",                      // window classes, crash dumps, handover event
    .log = "riddick",                        // log file prefix
    .settings = "settings.toml",          // settings file beside the exe
    .splash = L"splash",                  // optional splash.png or splash.bmp beside the exe
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xbe with its folders beside it.",
    .images = {{"default.xbe", "Riddick"}},  // each recompiled xbe and its exe, for title launches
    .options = {{"skip_intro", &g_skip_intro, nullptr}, {"widescreen", nullptr, &g_widescreen_setting},
                {"async_shaders", &gpu::g_async_shaders, nullptr},
                {"upscaler", nullptr, &gpu::g_upscaler},
                {"upscale_preset", nullptr, &gpu::g_upscale_preset}, {"fov", nullptr, &g_fov},
                {"hdr", &gpu::g_hdr, nullptr}, {"hdr_brightness", nullptr, &gpu::g_hdr_paper}},                        // game settings kept in the settings file
    .load = nullptr,                      // reads more from the settings file's toml::table
    .save = nullptr,                      // writes more into it
    .init = [] {
        kernel::g_hide_file = SeeIntroVideo;
#ifndef _WIN32
        gpu::g_upscaler = 0;  // FSR and XeSS are the Direct3D 12 renderer's: Linux draws with Vulkan
#endif
        if (g_widescreen_setting) app::g_widescreen = g_widescreen_setting == 2;
    },                      // after the settings load, before the window and boot
    .loaded = [] { RiddickRecompMenuInit(); RiddickProfileInit(); },                    // image in memory, before its entry point runs
    .window = nullptr,                    // the game window is up
    .message = nullptr,                   // window messages first; true takes one
    .ui = nullptr,                        // ImGui drawing each frame
    .pad = PadInput,                       // keyboard as port 0, scripted pad (pad_input.cpp)
    .rumble = nullptr,                    // changes a rumble before it is set
};
