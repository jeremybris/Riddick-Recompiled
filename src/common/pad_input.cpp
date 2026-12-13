// Keyboard as the controller in port 0, and a scripted pad for unattended testing.
//
// Keyboard (only while the game window has the focus; merged with a real controller if one is plugged in):
//   W A S D        left stick            I J K L     right stick
//   arrow keys     D-pad                 Enter       START          Backspace   BACK
//   Space          A                     E           B
//   Q              X                     R           Y
//   1              white                 2           black
//   Z              left trigger          C           right trigger
//   F              left stick click      V           right stick click
//
// Script: set RIDDICK_INPUT_SCRIPT to a text file of lines "<from seconds> <to seconds> <NAME>", times counted from the
// first poll, or from RIDDICK_INPUT_T0 (Unix time in milliseconds) when that is set. Names: UP DOWN LEFT RIGHT START BACK LTHUMB RTHUMB A B X Y BLACK WHITE LT RT LS_UP LS_DOWN LS_LEFT
// LS_RIGHT RS_UP RS_DOWN RS_LEFT RS_RIGHT. Lines starting with # are skipped. The script works without the window focus.
#ifdef _WIN32
#include <windows.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/input.h"
#include "core/log.h"
#ifndef _WIN32
#include "app/app.h"
#endif

namespace {

enum : uint16_t { kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kStart = 16, kBack = 32, kLThumb = 64, kRThumb = 128 };
enum { kA, kB, kX, kY, kBlack, kWhite, kLT, kRT };

struct Step {
    double from, to;
    uint16_t buttons;
    int analog;  // index, -1 none
    int lx, ly;  // -1, 0, 1
    int rx = 0, ry = 0;
};

std::vector<Step> g_script;
bool g_script_loaded = false;
std::chrono::steady_clock::time_point g_start;

void LoadScript() {
    g_script_loaded = true;
    g_start = std::chrono::steady_clock::now();
    if (const char* t0 = std::getenv("RIDDICK_INPUT_T0"); t0 && *t0) {
        using namespace std::chrono;
        auto since = system_clock::now().time_since_epoch() - milliseconds(std::atoll(t0));
        g_start -= duration_cast<steady_clock::duration>(since);
    }
    const char* path = std::getenv("RIDDICK_INPUT_SCRIPT");
    if (!path || !*path) return;
    FILE* f = std::fopen(path, "r");
    if (!f) {
        LOGE("input script: cannot open %s", path);
        return;
    }
    static const struct {
        const char* name;
        uint16_t buttons;
        int analog, lx, ly;
    } kNames[] = {{"UP", kUp, -1, 0, 0},        {"DOWN", kDown, -1, 0, 0},     {"LEFT", kLeft, -1, 0, 0},
                  {"RIGHT", kRight, -1, 0, 0},  {"START", kStart, -1, 0, 0},   {"BACK", kBack, -1, 0, 0},
                  {"LTHUMB", kLThumb, -1, 0, 0}, {"RTHUMB", kRThumb, -1, 0, 0}, {"A", 0, kA, 0, 0},
                  {"B", 0, kB, 0, 0},           {"X", 0, kX, 0, 0},            {"Y", 0, kY, 0, 0},
                  {"BLACK", 0, kBlack, 0, 0},   {"WHITE", 0, kWhite, 0, 0},    {"LT", 0, kLT, 0, 0},
                  {"RT", 0, kRT, 0, 0},         {"LS_UP", 0, -1, 0, 1},        {"LS_DOWN", 0, -1, 0, -1},
                  {"LS_LEFT", 0, -1, -1, 0},    {"LS_RIGHT", 0, -1, 1, 0}};
    static const struct {
        const char* name;
        int rx, ry;
    } kRight[] = {{"RS_UP", 0, 1}, {"RS_DOWN", 0, -1}, {"RS_LEFT", -1, 0}, {"RS_RIGHT", 1, 0}};
    char line[128], name[32];
    while (std::fgets(line, sizeof(line), f)) {
        double from, to;
        if (line[0] == '#' || std::sscanf(line, "%lf %lf %31s", &from, &to, name) != 3) continue;
        for (auto& n : kNames)
            if (!std::strcmp(n.name, name)) g_script.push_back({from, to, n.buttons, n.analog, n.lx, n.ly});
        for (auto& n : kRight)
            if (!std::strcmp(n.name, name)) g_script.push_back({from, to, 0, -1, 0, 0, n.rx, n.ry});
    }
    std::fclose(f);
    LOGR("input script: %zu steps from %s", g_script.size(), path);
}

#ifdef _WIN32
bool Key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool Focused() {
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
}
#else
// Linux: the runtime's window keeps the keys by their Windows codes, and holds none without the keyboard focus
enum { VK_BACK = 0x08, VK_RETURN = 0x0D, VK_SPACE = 0x20, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28 };

bool Key(int vk) { return app::KeyHeld(vk); }

bool Focused() { return true; }
#endif

int16_t Axis(int dir, int16_t current) { return dir > 0 ? 32767 : dir < 0 ? -32768 : current; }

}  // namespace

void RiddickPadInput(int port, input::Pad& p) {
    if (port != 0) return;
    if (!g_script_loaded) LoadScript();

    if (!g_script.empty()) {
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
        p.connected = true;
        for (const Step& s : g_script) {
            if (t < s.from || t >= s.to) continue;
            p.buttons |= s.buttons;
            if (s.analog >= 0) p.analog[s.analog] = 0xFF;
            p.lx = Axis(s.lx, p.lx);
            p.ly = Axis(s.ly, p.ly);
            p.rx = Axis(s.rx, p.rx);
            p.ry = Axis(s.ry, p.ry);
        }
    }

    // live presses for testing: RIDDICK_INPUT_LIVE names a file; when it appears, its one word (START A B UP DOWN) is
    // pressed for 300 ms and the file is deleted
    {
        using clock = std::chrono::steady_clock;
        static const char* live = std::getenv("RIDDICK_INPUT_LIVE");
        static clock::time_point checked, pressed;
        static uint16_t live_buttons = 0;
        static int live_analog = -1, live_ly = 0, live_rx = 0, live_ms = 300;
        static bool live_on = false;
        auto now = clock::now();
        if (live && *live && now - checked > std::chrono::milliseconds(50)) {
            checked = now;
            if (FILE* f = std::fopen(live, "r")) {
                char name[32] = {};
                std::fscanf(f, "%31s", name);
                std::fclose(f);
                std::remove(live);
                live_buttons = !std::strcmp(name, "START") ? kStart : !std::strcmp(name, "UP") ? kUp : !std::strcmp(name, "DOWN") ? kDown : !std::strcmp(name, "LEFT") ? kLeft : !std::strcmp(name, "RIGHT") ? kRight : 0;
                live_analog = !std::strcmp(name, "A") ? kA : !std::strcmp(name, "B") ? kB : -1;
                // sticks are held for 2 s: WALK is the left stick forward, TURN the right stick to the right
                live_ly = !std::strcmp(name, "WALK") ? 1 : !std::strcmp(name, "BACKUP") ? -1 : 0;
                live_rx = !std::strcmp(name, "TURN") ? 1 : !std::strcmp(name, "TURNL") ? -1 : 0;
                live_ms = live_ly || live_rx ? 2000 : 300;
                pressed = now;
                live_on = true;
            }
        }
        if (live_on && now - pressed < std::chrono::milliseconds(live_ms)) {
            p.connected = true;
            p.buttons |= live_buttons;
            p.ly = Axis(live_ly, p.ly);
            p.rx = Axis(live_rx, p.rx);
            if (live_analog >= 0) p.analog[live_analog] = 0xFF;
        } else {
            live_on = false;
        }
    }

    // the keyboard is always a controller in port 0, so the game finds a pad on a PC without one
    p.connected = true;
    if (!Focused()) return;
    static const struct {
        int vk;
        uint16_t button;
    } kButtons[] = {{VK_UP, kUp},       {VK_DOWN, kDown},  {VK_LEFT, kLeft}, {VK_RIGHT, kRight},
                    {VK_RETURN, kStart}, {VK_BACK, kBack}, {'F', kLThumb},   {'V', kRThumb}};
    for (auto& k : kButtons)
        if (Key(k.vk)) p.buttons |= k.button;
    static const struct {
        int vk, analog;
    } kAnalog[] = {{VK_SPACE, kA}, {'E', kB}, {'Q', kX}, {'R', kY}, {'2', kBlack}, {'1', kWhite}, {'Z', kLT}, {'C', kRT}};
    for (auto& k : kAnalog)
        if (Key(k.vk)) p.analog[k.analog] = 0xFF;
    p.lx = Axis(int(Key('D')) - int(Key('A')), p.lx);
    p.ly = Axis(int(Key('W')) - int(Key('S')), p.ly);
    p.rx = Axis(int(Key('L')) - int(Key('J')), p.rx);
    p.ry = Axis(int(Key('I')) - int(Key('K')), p.ry);
}
