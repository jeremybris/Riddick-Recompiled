// Linux: Dear ImGui's platform side over SDL3, where Windows has imgui_impl_win32 (the bundled imgui_impl_sdl3 is for
// an older SDL). The main thread gives it the window's events, the renderer's thread starts the frames; both hold
// UiLock. SDL's window, cursor and text input are the main thread's, so what a frame wants of them (the cursor's
// shape, the keyboard for a text field) is left in atomics and asked for with an event of our own.
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <mutex>
#include <utility>

#include <imgui.h>

#include "app/app.h"
#include "core/input.h"

namespace app {

namespace {

bool g_ready = false;
std::atomic<float> g_width{0}, g_height{0};  // the window in pixels, what the renderer draws to
float g_scale_x = 1, g_scale_y = 1;          // main thread: SDL's mouse coordinates into pixels
int g_buttons = 0;                           // main thread: mouse buttons held, for the capture
uint64_t g_time = 0;
uint32_t g_sync = 0;                         // our event: the main thread is to take up what the frame wants
constexpr int kHidden = -1;
std::atomic<int> g_cursor_want{ImGuiMouseCursor_Arrow};
std::atomic<bool> g_text_want{false};
int g_cursor = ImGuiMouseCursor_Arrow;       // main thread: as they are
bool g_text = false;
SDL_Cursor* g_cursors[ImGuiMouseCursor_COUNT] = {};

// main thread
void ReadSize() {
    SDL_Window* window = static_cast<SDL_Window*>(Window());
    int w = 0, h = 0, pw = 0, ph = 0;
    if (!window || !SDL_GetWindowSize(window, &w, &h) || !SDL_GetWindowSizeInPixels(window, &pw, &ph)) return;
    g_width = float(pw);
    g_height = float(ph);
    g_scale_x = w > 0 ? float(pw) / float(w) : 1.0f;
    g_scale_y = h > 0 ? float(ph) / float(h) : 1.0f;
}

// main thread: the cursor and the text input as the last frame wanted them
void Sync() {
    SDL_Window* window = static_cast<SDL_Window*>(Window());
    if (int want = g_cursor_want; want != g_cursor) {
        g_cursor = want;
        if (want == kHidden) {
            SDL_HideCursor();
        } else {
            SDL_SetCursor(g_cursors[want] ? g_cursors[want] : g_cursors[ImGuiMouseCursor_Arrow]);
            SDL_ShowCursor();
        }
    }
    if (bool want = g_text_want; want != g_text && window) {
        g_text = want;
        if (want) SDL_StartTextInput(window);
        else SDL_StopTextInput(window);
    }
}

// letters, digits and signs by what the layout makes of the key, the keypad by its place
ImGuiKey Key(SDL_Keycode key, SDL_Scancode code) {
    switch (code) {
        case SDL_SCANCODE_KP_0: return ImGuiKey_Keypad0;
        case SDL_SCANCODE_KP_1: return ImGuiKey_Keypad1;
        case SDL_SCANCODE_KP_2: return ImGuiKey_Keypad2;
        case SDL_SCANCODE_KP_3: return ImGuiKey_Keypad3;
        case SDL_SCANCODE_KP_4: return ImGuiKey_Keypad4;
        case SDL_SCANCODE_KP_5: return ImGuiKey_Keypad5;
        case SDL_SCANCODE_KP_6: return ImGuiKey_Keypad6;
        case SDL_SCANCODE_KP_7: return ImGuiKey_Keypad7;
        case SDL_SCANCODE_KP_8: return ImGuiKey_Keypad8;
        case SDL_SCANCODE_KP_9: return ImGuiKey_Keypad9;
        case SDL_SCANCODE_KP_PERIOD: return ImGuiKey_KeypadDecimal;
        case SDL_SCANCODE_KP_DIVIDE: return ImGuiKey_KeypadDivide;
        case SDL_SCANCODE_KP_MULTIPLY: return ImGuiKey_KeypadMultiply;
        case SDL_SCANCODE_KP_MINUS: return ImGuiKey_KeypadSubtract;
        case SDL_SCANCODE_KP_PLUS: return ImGuiKey_KeypadAdd;
        case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
        case SDL_SCANCODE_KP_EQUALS: return ImGuiKey_KeypadEqual;
        default: break;
    }
    if (key >= SDLK_A && key <= SDLK_Z) return ImGuiKey(ImGuiKey_A + int(key - SDLK_A));
    if (key >= SDLK_0 && key <= SDLK_9) return ImGuiKey(ImGuiKey_0 + int(key - SDLK_0));
    if (key >= SDLK_F1 && key <= SDLK_F12) return ImGuiKey(ImGuiKey_F1 + int(key - SDLK_F1));
    switch (key) {
        case SDLK_TAB: return ImGuiKey_Tab;
        case SDLK_LEFT: return ImGuiKey_LeftArrow;
        case SDLK_RIGHT: return ImGuiKey_RightArrow;
        case SDLK_UP: return ImGuiKey_UpArrow;
        case SDLK_DOWN: return ImGuiKey_DownArrow;
        case SDLK_PAGEUP: return ImGuiKey_PageUp;
        case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
        case SDLK_HOME: return ImGuiKey_Home;
        case SDLK_END: return ImGuiKey_End;
        case SDLK_INSERT: return ImGuiKey_Insert;
        case SDLK_DELETE: return ImGuiKey_Delete;
        case SDLK_BACKSPACE: return ImGuiKey_Backspace;
        case SDLK_SPACE: return ImGuiKey_Space;
        case SDLK_RETURN: return ImGuiKey_Enter;
        case SDLK_ESCAPE: return ImGuiKey_Escape;
        case SDLK_APOSTROPHE: return ImGuiKey_Apostrophe;
        case SDLK_COMMA: return ImGuiKey_Comma;
        case SDLK_MINUS: return ImGuiKey_Minus;
        case SDLK_PERIOD: return ImGuiKey_Period;
        case SDLK_SLASH: return ImGuiKey_Slash;
        case SDLK_SEMICOLON: return ImGuiKey_Semicolon;
        case SDLK_EQUALS: return ImGuiKey_Equal;
        case SDLK_LEFTBRACKET: return ImGuiKey_LeftBracket;
        case SDLK_BACKSLASH: return ImGuiKey_Backslash;
        case SDLK_RIGHTBRACKET: return ImGuiKey_RightBracket;
        case SDLK_GRAVE: return ImGuiKey_GraveAccent;
        case SDLK_CAPSLOCK: return ImGuiKey_CapsLock;
        case SDLK_SCROLLLOCK: return ImGuiKey_ScrollLock;
        case SDLK_NUMLOCKCLEAR: return ImGuiKey_NumLock;
        case SDLK_PRINTSCREEN: return ImGuiKey_PrintScreen;
        case SDLK_PAUSE: return ImGuiKey_Pause;
        case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
        case SDLK_LSHIFT: return ImGuiKey_LeftShift;
        case SDLK_LALT: return ImGuiKey_LeftAlt;
        case SDLK_LGUI: return ImGuiKey_LeftSuper;
        case SDLK_RCTRL: return ImGuiKey_RightCtrl;
        case SDLK_RSHIFT: return ImGuiKey_RightShift;
        case SDLK_RALT: return ImGuiKey_RightAlt;
        case SDLK_RGUI: return ImGuiKey_RightSuper;
        case SDLK_APPLICATION: return ImGuiKey_Menu;
        default: return ImGuiKey_None;
    }
}

// the first controller steers the menus, as imgui_impl_win32 has XInput's first
void Gamepad(ImGuiIO& io) {
    input::Pad pad = input::First();
    if (!pad.connected) {
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        return;
    }
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    // input::Pad: the buttons' bits are d-pad up, down, left, right, start, back and the stick clicks; analog holds
    // A B X Y black white and the triggers, where black and white are the right and left shoulder
    constexpr ImGuiKey kButtons[] = {ImGuiKey_GamepadDpadUp,    ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft,
                                     ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadStart,    ImGuiKey_GamepadBack,
                                     ImGuiKey_GamepadL3,        ImGuiKey_GamepadR3};
    for (int i = 0; i < 8; i++) io.AddKeyEvent(kButtons[i], (pad.buttons >> i) & 1);
    constexpr ImGuiKey kFace[] = {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft,
                                  ImGuiKey_GamepadFaceUp,   ImGuiKey_GamepadR1,        ImGuiKey_GamepadL1};
    for (int i = 0; i < 6; i++) io.AddKeyEvent(kFace[i], pad.analog[i] != 0);
    // thresholds and dead zones as XInput's
    auto analog = [&](ImGuiKey key, float value, float from, float to) {
        float v = (value - from) / (to - from);
        io.AddKeyAnalogEvent(key, v > 0.10f, std::clamp(v, 0.0f, 1.0f));
    };
    analog(ImGuiKey_GamepadL2, pad.analog[6], 30, 255);
    analog(ImGuiKey_GamepadR2, pad.analog[7], 30, 255);
    constexpr float kDead = 7849;
    analog(ImGuiKey_GamepadLStickLeft, pad.lx, -kDead, -32768);
    analog(ImGuiKey_GamepadLStickRight, pad.lx, kDead, 32767);
    analog(ImGuiKey_GamepadLStickUp, pad.ly, kDead, 32767);
    analog(ImGuiKey_GamepadLStickDown, pad.ly, -kDead, -32768);
    analog(ImGuiKey_GamepadRStickLeft, pad.rx, -kDead, -32768);
    analog(ImGuiKey_GamepadRStickRight, pad.rx, kDead, 32767);
    analog(ImGuiKey_GamepadRStickUp, pad.ry, kDead, 32767);
    analog(ImGuiKey_GamepadRStickDown, pad.ry, -kDead, -32768);
}

}  // namespace

// main thread
void UiPlatformInit() {
    std::lock_guard lock(UiLock());
    ImGuiIO& io = ImGui::GetIO();
    io.BackendPlatformName = "sdl3_linux";
    io.BackendFlags |= ImGuiBackendFlags_HasMouseCursors | ImGuiBackendFlags_HasGamepad;
    constexpr std::pair<int, SDL_SystemCursor> kCursors[] = {
        {ImGuiMouseCursor_Arrow, SDL_SYSTEM_CURSOR_DEFAULT},        {ImGuiMouseCursor_TextInput, SDL_SYSTEM_CURSOR_TEXT},
        {ImGuiMouseCursor_ResizeAll, SDL_SYSTEM_CURSOR_MOVE},       {ImGuiMouseCursor_ResizeNS, SDL_SYSTEM_CURSOR_NS_RESIZE},
        {ImGuiMouseCursor_ResizeEW, SDL_SYSTEM_CURSOR_EW_RESIZE},   {ImGuiMouseCursor_ResizeNESW, SDL_SYSTEM_CURSOR_NESW_RESIZE},
        {ImGuiMouseCursor_ResizeNWSE, SDL_SYSTEM_CURSOR_NWSE_RESIZE}, {ImGuiMouseCursor_Hand, SDL_SYSTEM_CURSOR_POINTER},
        {ImGuiMouseCursor_NotAllowed, SDL_SYSTEM_CURSOR_NOT_ALLOWED}};
    for (auto [cursor, system] : kCursors) g_cursors[cursor] = SDL_CreateSystemCursor(system);
    g_sync = SDL_RegisterEvents(1);
    g_time = SDL_GetPerformanceCounter();
    ReadSize();
    g_ready = true;
}

// Main thread, each event before the game and the host see it. Like imgui_impl_win32's window procedure it keeps none
// of the keyboard's or the mouse's from them, whatever ImGui wants: only the event that is its own.
bool UiPlatformEvent(const void* sdl_event) {
    if (!g_ready) return false;
    const SDL_Event& e = *static_cast<const SDL_Event*>(sdl_event);
    if (e.type == g_sync && g_sync) {
        Sync();
        return true;
    }
    SDL_Window* window = static_cast<SDL_Window*>(Window());
    SDL_WindowID id = window ? SDL_GetWindowID(window) : 0;
    ImGuiIO& io = ImGui::GetIO();
    switch (e.type) {
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.windowID != id) break;
            io.AddMouseSourceEvent(e.motion.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
            io.AddMousePosEvent(e.motion.x * g_scale_x, e.motion.y * g_scale_y);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (e.button.windowID != id) break;
            int button = e.button.button == SDL_BUTTON_LEFT     ? 0
                         : e.button.button == SDL_BUTTON_RIGHT  ? 1
                         : e.button.button == SDL_BUTTON_MIDDLE ? 2
                         : e.button.button == SDL_BUTTON_X1     ? 3
                         : e.button.button == SDL_BUTTON_X2     ? 4
                                                                : -1;
            if (button < 0) break;
            io.AddMouseSourceEvent(e.button.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
            io.AddMouseButtonEvent(button, e.button.down);
            // a drag goes on outside the window
            int held = e.button.down ? g_buttons | (1 << button) : g_buttons & ~(1 << button);
            if (!held != !g_buttons) SDL_CaptureMouse(held != 0);
            g_buttons = held;
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (e.wheel.windowID != id) break;
            io.AddMouseSourceEvent(e.wheel.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
            io.AddMouseWheelEvent(-e.wheel.x, e.wheel.y);
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (e.window.windowID == id && !g_buttons) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (e.window.windowID == id) io.AddFocusEvent(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            if (e.key.windowID != id) break;
            io.AddKeyEvent(ImGuiMod_Ctrl, (e.key.mod & SDL_KMOD_CTRL) != 0);
            io.AddKeyEvent(ImGuiMod_Shift, (e.key.mod & SDL_KMOD_SHIFT) != 0);
            io.AddKeyEvent(ImGuiMod_Alt, (e.key.mod & SDL_KMOD_ALT) != 0);
            io.AddKeyEvent(ImGuiMod_Super, (e.key.mod & SDL_KMOD_GUI) != 0);
            if (ImGuiKey key = Key(e.key.key, e.key.scancode); key != ImGuiKey_None) io.AddKeyEvent(key, e.key.down);
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            if (e.text.windowID == id) io.AddInputCharactersUTF8(e.text.text);
            break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        case SDL_EVENT_WINDOW_SHOWN:
            if (e.window.windowID == id) ReadSize();
            break;
    }
    return false;
}

// the renderer's thread, at each frame's start
void UiPlatformNewFrame() {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {g_width, g_height};
    io.DisplayFramebufferScale = {1.0f, 1.0f};
    uint64_t now = SDL_GetPerformanceCounter();
    io.DeltaTime = now > g_time ? float(double(now - g_time) / double(SDL_GetPerformanceFrequency())) : 1.0f / 60.0f;
    g_time = now;

    // The cursor as imgui_impl_win32 has it: the system's in ImGui's shape, and none while ImGui draws its own (an
    // open menu sets io.MouseDrawCursor) or wants none. The text input runs while a text field has the keyboard.
    bool changed = false;
    if (!(io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange)) {
        ImGuiMouseCursor cursor = ImGui::GetMouseCursor();
        int want = io.MouseDrawCursor || cursor == ImGuiMouseCursor_None ? kHidden : int(cursor);
        changed |= g_cursor_want.exchange(want) != want;
    }
    changed |= g_text_want.exchange(io.WantTextInput) != io.WantTextInput;
    if (changed && g_sync) {
        SDL_Event e{};
        e.type = g_sync;
        SDL_PushEvent(&e);
    }
    Gamepad(io);
}

}  // namespace app
