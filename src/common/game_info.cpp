#include "app/app.h"
#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "core/input.h"
#include "core/log.h"
#include "common/language.h"
#include "kernel/kernel.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif
#include <toml++/toml.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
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
int g_language = 0, g_language_booted = 0;
static int g_language_loaded = -1;  // what the settings file names, -1 when it names none or there is no file yet
uint32_t g_fov = 80;  // the view's field of view in degrees (recomp_menu.cpp)
extern bool g_invincible, g_unlimited_ammo;  // the cheats (src/game/cheats.cpp)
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

// ---- Language (common/language.h) ------------------------------------------------------------------------------------
static int LanguageOf(std::string code) {
    std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    for (int i = 0; i < kRiddickLanguageCount; i++)
        if (code.compare(0, 2, kRiddickLanguages[i].code) == 0 && (code.size() == 2 || !std::isalpha(uint8_t(code[2])))) return i;
    return -1;
}

// the language the player's desktop is in, as a locale name ("fr-FR", "pt_BR.UTF-8"); empty when it cannot be told
static std::string SystemLocale() {
#ifdef _WIN32
    wchar_t wide[LOCALE_NAME_MAX_LENGTH] = {};
    if (!LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), wide, LOCALE_NAME_MAX_LENGTH, 0)) return {};
    std::string name;
    for (const wchar_t* p = wide; *p; p++) name += char(*p);
    return name;
#else
    // as gettext reads them: LANGUAGE is a list, the first of it counts
    for (const char* variable : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"})
        if (const char* v = std::getenv(variable); v && *v && std::string(v) != "C" && std::string(v) != "POSIX") return v;
    return {};
#endif
}

// language in settings.toml: a code of common/language.h. Without one (a first start: no file, or one from before
// there was the setting), or with 'auto', the system's language is taken once and written back, so it is the
// player's own choice from then on.
static void LoadLanguage(const void* table) {
    const auto& t = *static_cast<const toml::table*>(table);
    g_language_loaded = LanguageOf(t["language"].value_or(std::string("auto")));
    if (g_language_loaded >= 0) g_language = g_language_loaded;
}

// The console's language setting, as the title reads it: the chosen language when the game's files have its content,
// English otherwise (the game does not look whether the folder it turns to is there).
static uint32_t ConsoleLanguage() {
    static uint32_t answer = 0;
    if (!answer) {
        const RiddickLanguage& l = kRiddickLanguages[g_language_booted];
        bool there = l.folder && kernel::GameFolderExists(std::string("D:\\") + l.folder);
        answer = there ? l.console : 1;
        LOGR("Language: %s%s", l.name, !l.folder ? ", which the game does not have: it plays in English"
                                       : !there  ? ", which this copy of the game does not have: it plays in English" : "");
    }
    return answer;
}

// before the title runs: settles the language
static void InitLanguage() {
    if (g_language_loaded < 0) {
        std::string system = SystemLocale();
        int found = LanguageOf(system);
        LOGR("Language: none chosen yet; the system's is \"%s\", %s", system.c_str(),
             found < 0 ? "which is not on the list: English" : kRiddickLanguages[found].name);
        g_language = std::max(found, 0);
        app::Save();
    }
    g_language_booted = g_language;
    kernel::g_language = ConsoleLanguage;
}

static void SaveLanguage(void* table) {
    static_cast<toml::table*>(table)->insert_or_assign("language", kRiddickLanguages[g_language].code);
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
                {"hdr", &gpu::g_hdr, nullptr}, {"hdr_brightness", nullptr, &gpu::g_hdr_paper},
                {"invincible", &g_invincible, nullptr}, {"unlimited_ammo", &g_unlimited_ammo, nullptr}},                        // game settings kept in the settings file
    .load = LoadLanguage,                 // reads more from the settings file's toml::table
    .save = SaveLanguage,                 // writes more into it
    .init = [] {
        kernel::g_hide_file = SeeIntroVideo;
        InitLanguage();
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
