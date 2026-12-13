#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace input {
struct Pad;
}

// the host side: window, settings
namespace app {

enum class DisplayMode : uint32_t { Fullscreen, Borderless, Windowed };
inline constexpr uint32_t kFpsCapRefresh = 1;  // fps_cap: the monitor's refresh rate

// what draws the frame
enum class Renderer : uint32_t { D3D11, D3D12, Vulkan };
inline const char* RendererName(Renderer r) {
    if (r == Renderer::D3D11) return "Direct3D 11";
    return r == Renderer::Vulkan ? "Vulkan" : "Direct3D 12";
}
Renderer DefaultRenderer();  // Vulkan on Wine and Proton, Direct3D 12 where it runs, else Direct3D 11

struct Settings {
    DisplayMode display_mode = DisplayMode::Borderless;
    uint32_t width = 0, height = 0;  // 0 is the desktop mode
    uint32_t render_percent = 100;   // of the output height
    uint32_t fps_cap = 60;           // 0 unlimited, kFpsCapRefresh the monitor's refresh rate
    bool vsync = true;
    uint32_t aniso = 0;              // 0 as the game asks
    Renderer renderer = DefaultRenderer();  // one that fails to start, or loses the GPU, gives way to the others
    bool custom_textures = true;     // images in textures\replacement\ beside the exe replace the game's
    bool dump_textures = false;      // each texture once into textures\dumps\ beside the exe
    uint32_t texture_dump_format = 0;  // 0 PNG, 1 DDS
    uint32_t audio_output = 0;         // audio::kOutputAuto, Stereo, Surround or Mono
    std::string join_ip;                   // co-op: a host past the LAN the system link search also asks
};

Settings& Get();
void Load();
void Save();
void LogSettings();  // every setting, as the settings file has them
void LogSystem();    // the machine and the settings, at a run's start
void ApplyDisplay();  // any thread
struct Mode {
    uint32_t width, height;
};
Mode Desktop();
Mode Output();
float RenderScale(uint32_t guest_height);
// the output is 3:2 or wider: the console reports a widescreen TV and the frame is shown 16:9, else 4:3 as on a 4:3 TV
bool Widescreen();
// local change (Riddick port): the player's choice, set before the first Widescreen() call: -1 leaves it to the game
// and the display, 0 is 4:3, 1 is 16:9
inline int g_widescreen = -1;
// local change (Jade Empire port): the shape the finished frame is shown in, for a w by h output. g_frame_aspect 0
// keeps the console's (16:9 when Widescreen(), else 4:3), below 0 fills the output, above 0 is that width / height.
inline float g_frame_aspect = 0;
inline float FrameAspect(float w, float h) {
    if (g_frame_aspect < 0 && h > 0) return w / h;
    if (g_frame_aspect > 0) return g_frame_aspect;
    return Widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f;
}

std::filesystem::path ExeDir();
// The command line: the value of "--name <value>" or "--name=<value>" (empty without), and whether "--name" is there.
std::wstring Arg(const wchar_t* name);
bool Flag(const wchar_t* name);
// Where the game writes its settings, saves, logs and built code: the folder of --data <folder>, or of
// RECOMPLAUNCHER_DATA when a launcher keeps the game's data, else the executable's folder. CacheDir is for what can
// be made again (shaders, the translated code): DataDir()/cache when the data was moved, else the executable's folder.
std::filesystem::path DataDir();
bool DataMoved();
std::filesystem::path CacheDir();
// A line for whoever started the game with its output piped (a launcher's setup step), in UTF-8
void Print(const std::wstring& line);
// the game in assets (game_files.cpp): its folder and this executable's xbe, from the extracted files or a disc
// image (.iso), which it mounts as D:; false after telling the player what is missing
struct GameFiles {
    std::filesystem::path dir;
    std::vector<uint8_t> xbe;
};
bool FindGame(GameFiles& game);
std::string Sha1(const std::vector<uint8_t>& data);  // lower case hex
// the recompiled code, <exe>.dll, built from the game in assets when missing or out of date (game_code.cpp) and
// loaded; false after telling the player why the game cannot start, or when they chose not to start it yet
bool PrepareGameCode(const GameFiles& game);
// the same with no window, for --prepare: prints "progress <0 to 1> <text>" lines and, last, why it failed
bool PrepareGameCodeQuiet(const GameFiles& game);
int Instance();  // --instance N on the command line, 0 without: a second copy on this PC for system link tests
void* Window();  // HWND; on Linux the SDL_Window*
#ifndef _WIN32
// Linux: Dear ImGui's platform side over SDL3 (app/ui_sdl_linux.cpp), where Windows has imgui_impl_win32.
// The window thread gives it each SDL_Event (true: ImGui wants it kept from the game), the renderer starts its frame
// with UiPlatformNewFrame in place of ImGui_ImplWin32_NewFrame. All under UiLock.
void UiPlatformInit();                     // after ImGui::CreateContext and the window
bool UiPlatformEvent(const void* sdl_event);
void UiPlatformNewFrame();
// GameInfo::message on Linux gets key presses in Windows' terms, so a game's hooks read the same on both: msg
// kMsgKeyDown or kMsgKeyUp (WM_KEYDOWN, WM_KEYUP) with wp the Windows virtual-key code (VK_F1 0x70, letters and
// digits their upper case ASCII, VK_ESCAPE 0x1B ...), and kMsgClose (WM_CLOSE) when the window is asked to close.
inline constexpr uint32_t kMsgClose = 0x0010, kMsgKeyDown = 0x0100, kMsgKeyUp = 0x0101;
bool KeyHeld(int windows_vk);              // the key is down and the game window has the keyboard (GetAsyncKeyState)
void RequestClose();                       // any thread: as the window's close button
// a message box with OK (yes_no false) or Yes and No; true for OK or Yes. Any thread, with or without a window.
bool MessageBox(const std::string& title, const std::string& text, bool error = false, bool yes_no = false);
// GameInfo's wide texts and the command line as UTF-8 and back (main.cpp); wchar_t is UTF-32 here
std::string Utf8(const std::wstring& text);
std::wstring Wide(const std::string& utf8);
#endif
// boot splash: GameInfo::splash .bmp or .png beside the exe, up before the game window
bool OpenSplash();        // window thread, at launch; false without one, and the game window opens at once
void SplashFirstFrame();  // the game's first Swap: waits out the splash's minimum, then opens the game window
void CloseSplash();       // window thread
void OpenGameWindow(bool apply = true);  // any thread but the window thread's; returns once the window is up
// relaunched: the previous instance keeps its window up until this one has shown its first frames (handover.cpp)
bool StartHandover();   // window thread, at launch; true: the game window starts hidden
bool HandingOver();
void FinishHandover();  // any thread but the window thread's: opens the game window, lets the old instance go

// held around ImGui: the window thread's messages and the renderer's frame
std::recursive_mutex& UiLock();

// what the game repo defines once
struct Option {  // a setting in the settings file, flag or value
    const char* key;
    bool* flag;
    uint32_t* value;
};
struct GameInfo {
    const wchar_t* title;        // window and splash
    const wchar_t* short_title;  // message boxes
    const wchar_t* name;         // window classes, crash dumps, handover event
    const char* log;             // log prefix
    const char* settings;        // settings file beside the exe
    const wchar_t* splash;       // .bmp or .png beside the exe
    const wchar_t* missing;      // message when neither the game files nor a disc image are found
    std::vector<std::pair<const char*, const char*>> images;  // xbe file name, executable name
    std::vector<Option> options;
    // the settings file's toml::table, for what options cannot hold
    void (*load)(const void* table);
    void (*save)(void* table);
    void (*init)();                // after the settings load, before the window and boot
    void (*loaded)();              // image in memory, before its entry runs
    void (*window)(void* hwnd);    // the game window is up, before boot
    // window thread, each message after ImGui's; true returns result instead of the host's handling
    bool (*message)(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
    void (*ui)(double fps);        // each frame inside the ImGui frame, UiLock held
    void (*pad)(int port, input::Pad& pad);  // a polled pad before the game gets it
    void (*rumble)(int port, uint16_t& left, uint16_t& right);
    // xbe file name, SHA-1: other releases the executable runs, each from its own [xbe] named config
    std::vector<std::pair<const char*, const char*>> releases;
    // local change (Jade Empire port): what the console reports and the frame is shown as. -1 follows the display
    // (16:9 on one 3:2 or wider), 0 is always 4:3, 1 always 16:9. For a game that draws 4:3 whatever it is told.
    int widescreen = -1;
};
extern const GameInfo kGame;

// sleeps out the rest of the frame for the fps cap
void Pace();

}  // namespace app
