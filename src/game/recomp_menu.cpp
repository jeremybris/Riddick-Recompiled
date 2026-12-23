// The "Recomp" page of the game's own Options menu: the port's settings, drawn and operated by the game.
//
// The menus are data: Content\GUI\CubeWnd.xcr is a compiled registry of windows (the tile cube's pages), each a
// CubeMenu of CubeButton, CubeText, CubeOptionButton and CubeOptionMeter children. An option button steps a named
// value in the engine's options registry and the meter shows it. So the page needs no drawing code: the file is read
// when the game starts, a "Recomp" button is added to options_main and an options_recomp window with one option per
// setting, and the title is given the result in place of its own file. Nothing in the game's folder is changed.
//
// The values: the settings file is what holds them. The engine applies its options in one function (0x1A900, the
// "option_update" command, also run when a profile loads and when defaults are restored). After it, the host writes
// its settings into the registry, or, when the player has just stepped an option, reads them back and applies them.
#include <string.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif
#include <string>
#include <vector>

#include "app/app.h"
#include "common/language.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

namespace kernel {
extern std::string (*g_redirect_file)(const std::string& name);  // sdk/runtime/kernel/files.cpp
}

// the game settings of the settings file (game_info.cpp)
extern bool g_skip_intro;
extern uint32_t g_widescreen_setting;  // 0 as the display is, 1 4:3, 2 16:9
extern bool g_invincible, g_unlimited_ammo;  // the cheats (cheats.cpp)
extern uint32_t g_fov;                 // the view's field of view in degrees, the game's own is 80

namespace {

// ---- the compiled registry -----------------------------------------------------------------------------------------
// "MOS DATAFILE2.0", then three chunks, each named in a 48 byte entry (name, next entry, offset, size, count, 0x100):
// XCR_STRDATA (u16 tag, text, 0, padded to even), XCR_STROFFSETS (u32 per string, into the string data) and
// XCR_REGISTRYNODES (u16 children << 4, u16 name, u16 value, u16 first child; a node's children are consecutive).
struct Node {
    std::string name, value;
    std::vector<Node> kids;

    Node* Find(const char* n, const char* v = nullptr) {
        for (Node& k : kids)
            if (!_stricmp(k.name.c_str(), n) && (!v || !_stricmp(k.value.c_str(), v))) return &k;
        return nullptr;
    }
    Node& Add(std::string n, std::string v) {
        kids.push_back({std::move(n), std::move(v), {}});
        return kids.back();
    }
    void Set(const char* n, std::string v) {
        if (Node* k = Find(n)) k->value = std::move(v);
        else Add(n, std::move(v));
    }
};

constexpr uint32_t kEntryOffset = 0x20, kEntrySize = 0x24, kEntryCount = 0x28;
constexpr uint32_t kStrData = 0x30, kStrOffsets = 0x60, kNodes = 0x90, kData = 0xC0;
constexpr uint16_t kTag = 0x64, kEmptyTag = 0x8064;

uint32_t U32(const std::vector<uint8_t>& d, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= d.size()) std::memcpy(&v, d.data() + at, 4);
    return v;
}
uint16_t U16(const std::vector<uint8_t>& d, size_t at) {
    uint16_t v = 0;
    if (at + 2 <= d.size()) std::memcpy(&v, d.data() + at, 2);
    return v;
}

bool Read(const std::vector<uint8_t>& d, Node& root) {
    if (d.size() < kData || std::memcmp(d.data(), "MOS DATAFILE2.0", 15) != 0) return false;
    if (std::memcmp(d.data() + kStrData, "XCR_STRDATA", 11) != 0 || std::memcmp(d.data() + kNodes, "XCR_REGISTRYNODES", 17) != 0) return false;
    uint32_t str = U32(d, kStrData + kEntryOffset), off = U32(d, kStrOffsets + kEntryOffset), strings = U32(d, kStrOffsets + kEntryCount);
    uint32_t nodes = U32(d, kNodes + kEntryOffset), count = U32(d, kNodes + kEntryCount);
    if (off + strings * 4ull > d.size() || nodes + count * 8ull > d.size() || !count) return false;
    auto text = [&](uint32_t i) -> std::string {
        if (i >= strings) return {};
        size_t at = size_t(str) + U32(d, off + i * 4) + 2, end = at;
        while (end < d.size() && d[end]) end++;
        return at <= d.size() ? std::string(d.begin() + at, d.begin() + end) : std::string();
    };
    bool ok = true;
    auto build = [&](auto&& self, uint32_t i, int depth) -> Node {
        Node n;
        if (i >= count || depth > 32) {
            ok = false;
            return n;
        }
        size_t at = nodes + i * 8ull;
        n.name = text(U16(d, at + 2));
        n.value = text(U16(d, at + 4));
        uint32_t kids = U16(d, at) >> 4, first = U16(d, at + 6);
        n.kids.reserve(kids + 4);
        for (uint32_t k = 0; k < kids; k++) n.kids.push_back(self(self, first + k, depth + 1));
        return n;
    };
    root = build(build, 0, 0);
    return ok;
}

bool Write(const Node& root, std::vector<uint8_t>& out) {
    std::vector<uint8_t> strdata;
    std::vector<uint32_t> offsets;
    std::map<std::string, uint16_t> ids;
    auto id = [&](const std::string& s) {
        auto it = ids.find(s);
        if (it != ids.end()) return it->second;
        uint16_t tag = s.empty() ? kEmptyTag : kTag;
        offsets.push_back(uint32_t(strdata.size()));
        strdata.insert(strdata.end(), {uint8_t(tag), uint8_t(tag >> 8)});
        strdata.insert(strdata.end(), s.begin(), s.end());
        strdata.push_back(0);
        if (strdata.size() & 1) strdata.push_back(0);
        return ids[s] = uint16_t(offsets.size() - 1);
    };
    id("");  // the first string is the empty one
    // breadth first: every node's children end up consecutive
    std::vector<const Node*> order{&root};
    std::vector<uint8_t> nodes;
    for (size_t i = 0; i < order.size(); i++) {
        const Node* n = order[i];
        uint16_t rec[4] = {uint16_t(n->kids.size() << 4), id(n->name), id(n->value), uint16_t(order.size())};
        for (const Node& k : n->kids) order.push_back(&k);
        nodes.insert(nodes.end(), reinterpret_cast<uint8_t*>(rec), reinterpret_cast<uint8_t*>(rec) + 8);
        if (n->kids.size() > 0xFFF) return false;
    }
    if (order.size() > 0xFFFF || offsets.size() > 0xFFFF) return false;

    out.assign(kData, 0);
    auto put = [&](size_t at, uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    auto entry = [&](size_t at, const char* name, uint32_t next, uint32_t offset, uint32_t size, uint32_t count) {
        std::memcpy(out.data() + at, name, std::strlen(name));
        put(at + 0x18, next);
        put(at + kEntryOffset, offset);
        put(at + kEntrySize, size);
        put(at + kEntryCount, count);
        put(at + 0x2C, 0x100);
    };
    std::memcpy(out.data(), "MOS DATAFILE2.0", 15);
    put(0x18, kStrData);
    put(0x20, kData);
    uint32_t str_at = kData, off_at = str_at + uint32_t(strdata.size()), node_at = off_at + uint32_t(offsets.size() * 4);
    entry(kStrData, "XCR_STRDATA", kStrOffsets, str_at, uint32_t(strdata.size()), uint32_t(strdata.size()));
    entry(kStrOffsets, "XCR_STROFFSETS", kNodes, off_at, uint32_t(offsets.size() * 4), uint32_t(offsets.size()));
    entry(kNodes, "XCR_REGISTRYNODES", 0, node_at, uint32_t(nodes.size()), uint32_t(order.size()));
    out.insert(out.end(), strdata.begin(), strdata.end());
    out.insert(out.end(), reinterpret_cast<uint8_t*>(offsets.data()), reinterpret_cast<uint8_t*>(offsets.data()) + offsets.size() * 4);
    out.insert(out.end(), nodes.begin(), nodes.end());
    return true;
}

// ---- the settings --------------------------------------------------------------------------------------------------
// Each is an integer option of the game: 0..steps, read from and written to the host's settings
constexpr uint32_t kFpsCaps[] = {30, 60, 120};
constexpr uint32_t kScales[] = {50, 75, 100, 150, 200, 300, 400};

struct Setting {
    const char* option;  // the name in the game's options registry
    const char* title;
    int steps;  // the highest value
    const char* low;   // labels beside the meter
    const char* high;
    int (*get)();
    void (*set)(int v);
    int page = 0;  // 0 the Recomp page, 1 the page behind its "More", 2 the Cheats page behind that one's
};

constexpr int kFovLow = 70, kFovStep = 5, kFovSteps = 10;  // 70 to 120 degrees

constexpr int kHdrLow = 100, kHdrStep = 50, kHdrSteps = 6;  // HDR white, in nits

const Setting kSettings[] = {
    {"RECOMP_WIDESCREEN", "Widescreen", 1, "4:3", "16:9",
     [] { return int(g_widescreen_setting == 0 ? app::Widescreen() : g_widescreen_setting == 2); },
     [](int v) { g_widescreen_setting = v ? 2 : 1; }},
    {"RECOMP_FPSCAP", "Framerate Cap", 2, "30", "120",
     [] {
         uint32_t cap = app::Get().fps_cap;
         return cap == 0 || cap > 90 ? 2 : cap == app::kFpsCapRefresh || cap > 45 ? 1 : 0;
     },
     [](int v) { app::Get().fps_cap = kFpsCaps[std::clamp(v, 0, 2)]; }},
    {"RECOMP_VSYNC", "VSync", 1, "Off", "On", [] { return int(app::Get().vsync); }, [](int v) { app::Get().vsync = v != 0; }},
    // windowed, borderless (the desktop's mode, no mode switch), exclusive fullscreen
    {"RECOMP_DISPLAYMODE", "Display Mode", 2, "Win", "Full",
     [] {
         app::DisplayMode m = app::Get().display_mode;
         return m == app::DisplayMode::Windowed ? 0 : m == app::DisplayMode::Borderless ? 1 : 2;
     },
     [](int v) {
         app::Get().display_mode = v == 0 ? app::DisplayMode::Windowed : v == 1 ? app::DisplayMode::Borderless : app::DisplayMode::Fullscreen;
         app::ApplyDisplay();
     }},
    // the height drawn at, in percent of the output's
    {"RECOMP_RESSCALE", "Resolution Scale", 6, "50", "400",
     [] {
         int best = 0;
         for (int i = 1; i < int(std::size(kScales)); i++)
             if (std::abs(int(app::Get().render_percent) - int(kScales[i])) < std::abs(int(app::Get().render_percent) - int(kScales[best]))) best = i;
         return best;
     },
     [](int v) { app::Get().render_percent = kScales[std::clamp(v, 0, int(std::size(kScales)) - 1)]; }},
    {"RECOMP_SKIPINTRO", "Skip Intro Videos", 1, "Off", "On", [] { return int(g_skip_intro); }, [](int v) { g_skip_intro = v != 0; }},
    // how a frame drawn below the screen's size is enlarged (gpu::g_upscaler): off, FSR 1, XeSS
    {"RECOMP_UPSCALER", "Upscaler", 2, "Off", "XeSS", [] { return int(gpu::g_upscaler); },
     [](int v) {
#ifdef _WIN32
         gpu::g_upscaler = uint32_t(std::clamp(v, 0, 2));
#else
         (void)v;  // FSR and XeSS are the Direct3D 12 renderer's: Linux draws with Vulkan
#endif
     }, 1},
    // the size drawn at while an upscaler is on (gpu::g_upscale_preset): Performance, Balanced, Quality, the screen's
    {"RECOMP_UPSCALEPRESET", "Upscaler Preset", 3, "Perf", "Full", [] { return int(gpu::g_upscale_preset); },
     [](int v) { gpu::g_upscale_preset = uint32_t(std::clamp(v, 0, 3)); }, 1},
    // the width of the view in play, in degrees: the game's own is 80
    {"RECOMP_FOV", "Field of View", kFovSteps, "70", "120",
     [] { return (std::clamp(int(g_fov), kFovLow, kFovLow + kFovStep * kFovSteps) - kFovLow + kFovStep / 2) / kFovStep; },
     [](int v) { g_fov = uint32_t(kFovLow + kFovStep * std::clamp(v, 0, kFovSteps)); }, 1},
    // HDR output (gpu::g_hdr): shown when Windows HDR is on for the display, the frame's brightest parts raised
    {"RECOMP_HDR", "HDR", 1, "Off", "On", [] { return int(gpu::g_hdr); }, [](int v) { gpu::g_hdr = v != 0; }, 1},
    // how bright white is with HDR on, in nits (gpu::g_hdr_paper)
    {"RECOMP_HDRBRIGHT", "HDR Brightness", kHdrSteps, "100", "400",
     [] { return (std::clamp(int(gpu::g_hdr_paper), kHdrLow, kHdrLow + kHdrStep * kHdrSteps) - kHdrLow + kHdrStep / 2) / kHdrStep; },
     [](int v) { gpu::g_hdr_paper = uint32_t(kHdrLow + kHdrStep * std::clamp(v, 0, kHdrSteps)); }, 1},
    // the language the game plays in (common/language.h), in the list's order; its name is the note under it. The
    // game reads it when it starts.
    {"RECOMP_LANGUAGE", "Language", kRiddickLanguageCount - 1, "", "", [] { return g_language; },
     [](int v) { g_language = std::clamp(v, 0, kRiddickLanguageCount - 1); }, 1},
    // the cheats (cheats.cpp), at once
    {"RECOMP_INVINCIBLE", "Invincibility", 1, "Off", "On", [] { return int(g_invincible); }, [](int v) { g_invincible = v != 0; }, 2},
    {"RECOMP_AMMO", "Unlimited Ammo", 1, "Off", "On", [] { return int(g_unlimited_ammo); }, [](int v) { g_unlimited_ammo = v != 0; }, 2},
};

// ---- the page ------------------------------------------------------------------------------------------------------
std::string Zeros() { return "0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0"; }

Node& Window(Node& parent, const char* cls, const std::string& rgn) {
    Node& w = parent.Add("WINDOW", "");
    w.Add("CLASSNAME", cls);
    w.Add("RGN", rgn);
    return w;
}

std::string Rgn(int x, int y, int w, int h) {
    char b[48];
    std::snprintf(b, sizeof(b), "%d, %d, %d, %d", x, y, w, h);
    return b;
}

bool AddPage(Node& root) {
    Node* options = root.Find("WINDOW", "options_main");
    Node* game = root.Find("WINDOW", "options_game");
    if (!options || !game) return false;

    // options_main: its buttons stand on rows 6 to 14 with a bar of tiles under each; the new one goes above them
    Node* first = nullptr;
    for (Node& k : options->kids)
        if (!first && k.name == "WINDOW") first = &k;
    Node* bar = options->Find("CELLROW7");
    if (!first || !bar) return false;
    const std::string bar_tiles = bar->value;
    options->Set("CELLROW5", bar_tiles);
    Node button{"WINDOW", "", {}};
    button.Add("CLASSNAME", "CubeButton");
    button.Add("RGN", "1, 4, 18, 1");
    button.Add("TEXT", "nc, Recomp");
    button.Add("SCRIPT_PRESSED", "cg_submenu \"options_recomp\"");
    options->kids.insert(options->kids.begin() + (first - options->kids.data()), std::move(button));

    // MainMenu_Real: its buttons stand on rows 5 to 15; "Quit Game" goes under them on row 17, with a bar of tiles
    // below it, and runs the engine's own quit command (the demo's menu has the same button)
    if (Node* menu = root.Find("WINDOW", "MainMenu_Real")) {
        for (Node& k : menu->kids) {
            if (k.name == "CELLROW17") k.value = Zeros();
            if (k.name == "CELLROW18") k.value = bar_tiles;
        }
        Node& quit = Window(*menu, "CubeButton", "1, 17, 18, 1");
        quit.Add("TEXT", "nc, Quit Game");
        quit.Add("SCRIPT_PRESSED", "quit");
    }

    // options_recomp, options_recomp2 and options_cheats: options_game's frame (heading rows, plain tiles below) with a
    // row pair per setting from row 5; the first page ends in a button to the second, that one in a button to the cheats
    static const char* const kPages[] = {"options_recomp", "options_recomp2", "options_cheats"};
    for (int number = 0; number < int(std::size(kPages)); number++) {
        Node page{"WINDOW", kPages[number], {}};
        for (const Node& k : game->kids)
            if (k.name != "WINDOW") page.kids.push_back(k);
        page.Set("ACCELLERATOR_1", "gui_cancel,,cg_prevmenu");
        page.Set("ACCELLERATOR_2", "gui_back,,cg_prevmenu");
        Window(page, "CubeText", "0, 2, 20, 2").Add("TEXT", number == 2 ? "nc, Cheats" : "nc, Recomp");
        int y = 4;  // a row above options_game's first: the notes under the settings need the room
        for (const Setting& s : kSettings) {
            if (s.page != number) continue;
            int cells = std::max(s.steps + 1, 3), x = 10 - cells / 2 - (cells & 1 ? 1 : 0);
            Node& b = Window(page, "CubeOptionButton", Rgn(1, y, 18, 2));
            b.Add("TEXT", std::string("nc, ") + s.title);
            b.Add("OPTION", s.option);
            b.Add("STEPS", std::to_string(s.steps));
            if (s.steps != 1) b.Add("MAX", std::to_string(s.steps));
            Node& m = Window(page, "CubeOptionMeter", Rgn(x, y + 1, cells, 1));
            m.Add("OPTION", s.option);
            if (s.steps != 1) m.Add("MAX", std::to_string(s.steps));
            if (*s.low) Window(page, "CubeText", Rgn(x - 3, y + 1, 3, 1)).Add("TEXT", std::string("s, ") + s.low);
            if (*s.high) Window(page, "CubeText", Rgn(x + cells, y + 1, 3, 1)).Add("TEXT", std::string("s, ") + s.high);
            y += 2;
        }
        if (number == 0) {
            // the note: the game lays out "Mode:", the host writes the settings in force after it (WriteNote)
            Window(page, "CubeText", "0, 16, 20, 1").Add("TEXT", "s, Mode:");
            page.Set("CELLROW19", bar_tiles);
            Node& more = Window(page, "CubeButton", "1, 18, 18, 1");
            more.Add("TEXT", "nc, More");
            more.Add("SCRIPT_PRESSED", "cg_submenu \"options_recomp2\"");
        } else if (number == 1) {
            // the note under Language: the game lays out "Language:", the host writes the chosen one's name after it
            Window(page, "CubeText", "0, 16, 20, 1").Add("TEXT", "s, Language:");
            Window(page, "CubeText", "0, 17, 20, 1").Add("TEXT", "s, Upscaler: Off, FSR, XeSS");
            Window(page, "CubeText", "0, 18, 20, 1").Add("TEXT", "s, Preset: Perf/Balanced/Quality/Full");
            Node& cheats = Window(page, "CubeButton", "1, 19, 18, 1");
            cheats.Add("TEXT", "nc, Cheats");
            cheats.Add("SCRIPT_PRESSED", "cg_submenu \"options_cheats\"");
        }
        root.kids.push_back(std::move(page));
    }
    return true;
}

std::string g_menu_file;  // the host path of the menus with the page, empty when it could not be made

// the title's menus with the page added, written beside the executable
void MakeMenus() {
    std::vector<uint8_t> file, out;
    Node root;
    const char* failed = !kernel::ReadGameFile("D:\\Content\\GUI\\CubeWnd.xcr", file) ? "found"
                         : !Read(file, root)                                         ? "read"
                         : !AddPage(root)                                            ? "extended"
                         : !Write(root, out)                                         ? "written"
                                                                                     : nullptr;
    if (failed) {
        LOGW("recomp menu: the game's menus could not be %s (%zu bytes), the Options menu is left as it is", failed, file.size());
        return;
    }
    std::error_code ec;
    std::filesystem::path dir = app::CacheDir() / "recomp";
    std::filesystem::create_directories(dir, ec);
    std::filesystem::path path = dir / "CubeWnd.xcr";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    f.close();
    if (!f) {
        LOGW("recomp menu: cannot write %s", path.string().c_str());
        return;
    }
    g_menu_file = path.string();
    LOGI("recomp menu: Options page added (%zu bytes of menus)", out.size());
}

// the title opens its menus: made then, when the game's files are there to read
std::string Redirect(const std::string& name) {
    static const char kTail[] = "\\gui\\cubewnd.xcr";
    constexpr size_t n = sizeof(kTail) - 1;
    if (name.size() < n || _stricmp(name.c_str() + name.size() - n, kTail) != 0) return {};
    static bool made = false;
    if (!made) {
        made = true;
        MakeMenus();
    }
    return g_menu_file;
}

// ---- the options registry ------------------------------------------------------------------------------------------
// The object option_update runs on has the system at +0x14; its virtual 27 gives the options registry, whose virtuals
// 77 and 99 set and get an integer by name: Set(name, value), Get(name, default, 1).
constexpr uint32_t kSystem = 0x14, kGetOptions = 27, kSetInt = 77, kGetInt = 99;

uint32_t Virtual(X86Context& ctx, uint32_t object, uint32_t index, std::initializer_list<uint32_t> args) {
    uint32_t ecx = ctx.ecx;
    ctx.ecx = object;
    uint32_t r = kernel::CallGuest(ctx, kernel::R32(kernel::R32(object) + index * 4), args);
    ctx.ecx = ecx;
    return r;
}

// ---- the note under the first page's settings ----------------------------------------------------------------------
// A CubeMenu holds its 20 by 20 tiles at +0x114, six bytes each. Text is laid onto them once, when the page is made,
// a character at a time by 0x1BD740 (row in ecx, column in half tiles in eax; arguments: menu, character, tiny,
// flags). The note is two rows of small text saying the settings in force, so the host writes it with the same
// function: when the game has laid out the "Mode:" the page's file has there, and after every change of a setting.
// The second page has such a note too: the name of the language chosen, under the Language setting.
constexpr uint32_t kPutChar = 0x1BD740, kCells = 0x114, kCellSize = 6, kMaxNoteRows = 2;
enum { kModeNote, kLanguageNote, kNoteKinds };
constexpr struct {
    const char* mark;  // what the page's file has there, in small text
    uint32_t rows;
} kNotes[kNoteKinds] = {{"Mode:", 2}, {"Language:", 1}};

struct Note {
    uint32_t menu = 0, vtable = 0, row = 0, col = 0, tiny = 0, flags = 0;
    int kind = 0;
    uint16_t first = 0;                     // the glyph of the note's first character, while the page lives
    uint8_t blank[kMaxNoteRows * 20 * kCellSize]{};  // the note's rows before any text
};
Note g_notes[kNoteKinds], g_seen;  // the notes of the pages that live, and one whose first characters are being laid out
int g_seen_chars = 0;
bool g_writing = false;

uint32_t NoteCell(const Note& n) { return n.menu + kCells + (n.row * 20 + n.col / 2) * kCellSize; }

void WriteLines(X86Context& ctx, Note& n, const char (*lines)[64]) {
    // the page may be gone: its object and the note's first tile have to be as they were left
    if (!n.menu || kernel::R32(n.menu) != n.vtable) return;
    uint32_t cell = NoteCell(n), rows = kNotes[n.kind].rows;
    if ((kernel::R16(cell) & 0xFF) != 2 || kernel::R16(cell + 2 + (n.col & 1) * 2) != n.first) return;
    std::memcpy(kernel::HostPtr(n.menu + kCells + n.row * 20 * kCellSize), n.blank, rows * 20 * kCellSize);
    X86Context kept = ctx;
    g_writing = true;
    for (uint32_t r = 0; r < rows; r++) {
        for (uint32_t i = 0; lines[r][i] && n.col + i < 40; i++) {
            ctx.ecx = n.row + r;
            ctx.eax = n.col + i;
            kernel::CallGuest(ctx, kPutChar, {n.menu, uint32_t(uint8_t(lines[r][i])), n.tiny, n.flags});
        }
    }
    g_writing = false;
    ctx = kept;
    n.first = kernel::R16(cell + 2 + (n.col & 1) * 2);
}

// what the game will do with a language: nothing for one it has no content for, and for one of its own only when
// that content is with this copy of the game (the USA disc has the English alone)
const char* LanguageRemark(int index) {
    static int known[kRiddickLanguageCount];  // 0 not looked for yet, 1 there, 2 missing
    const RiddickLanguage& l = kRiddickLanguages[index];
    if (!l.folder) return " (not in this game)";
    if (!known[index]) known[index] = kernel::GameFolderExists(std::string("D:\\") + l.folder) ? 1 : 2;
    if (known[index] == 2) return " (not on this disc)";
    return index != g_language_booted ? " (after a restart)" : "";
}

void WriteNote(X86Context& ctx) {
    char lines[kMaxNoteRows][64] = {};
    std::snprintf(lines[0], sizeof(lines[0]), "Language: %s%s", kRiddickLanguages[g_language].name, LanguageRemark(g_language));
    WriteLines(ctx, g_notes[kLanguageNote], lines);

    const app::Settings& set = app::Get();
    const char* mode = set.display_mode == app::DisplayMode::Windowed     ? "Windowed"
                       : set.display_mode == app::DisplayMode::Borderless ? "Windowed Fullscreen"
                                                                          : "Fullscreen";
    static const char* const kUpscalers[] = {"", "FSR", "XeSS"};
    static const char* const kPresets[] = {"Performance", "Balanced", "Quality", "Full Size"};
    std::snprintf(lines[0], sizeof(lines[0]), "Mode: %u%%, %s,", unsigned(set.render_percent), mode);
    if (gpu::g_upscaler == 0)
        std::snprintf(lines[1], sizeof(lines[1]), "Upscaler Off");
    else
        std::snprintf(lines[1], sizeof(lines[1]), "%s %s", kUpscalers[std::min<uint32_t>(gpu::g_upscaler, 2)],
                      kPresets[std::min<uint32_t>(gpu::g_upscale_preset, 3)]);
    WriteLines(ctx, g_notes[kModeNote], lines);
}

uint32_t g_names[std::size(kSettings)];  // the option names in guest memory
bool g_stepped = false;                   // the player stepped an option since the last sync

void Sync(X86Context& ctx, uint32_t self) {
    if (g_menu_file.empty() || !self) return;
    uint32_t system = kernel::R32(self + kSystem);
    if (!system) return;
    uint32_t options = Virtual(ctx, system, kGetOptions, {0});
    if (!options) return;
    if (!g_names[0]) {
        for (size_t i = 0; i < std::size(kSettings); i++) {
            size_t n = std::strlen(kSettings[i].option) + 1;
            g_names[i] = mem::AllocSystem(uint32_t(n));
            std::memcpy(kernel::HostPtr(g_names[i]), kSettings[i].option, n);
        }
    }
    bool changed = false;
    for (size_t i = 0; i < std::size(kSettings); i++) {
        const Setting& s = kSettings[i];
        int now = s.get();
        if (g_stepped) {
            int v = std::clamp(int(Virtual(ctx, options, kGetInt, {g_names[i], uint32_t(now), 1})), 0, s.steps);
            if (v != now) {
                s.set(v);
                changed = true;
                LOGI("recomp menu: %s = %d", s.option, v);
            }
        }
        Virtual(ctx, options, kSetInt, {g_names[i], uint32_t(s.get())});
    }
    g_stepped = false;
    if (changed) app::Save();
    WriteNote(ctx);
}

}  // namespace

// called before the title runs
namespace d3d {
extern bool (*g_frame_waiting)();  // sdk/runtime/xdk/d3d8.cpp
}

// The game's vertical blank handler (sub_00241B70) shows the next frame of its queue (0x557A58) once its blank count
// reaches the swap interval (0x53BFE4), and gives the frame shown before back to the renderer, which spins in
// sub_00242500 until it has one. True while a frame is queued at an interval of one blank.
static bool FrameWaiting() {
    auto r32 = [](uint32_t va) { return *static_cast<const uint32_t*>(kernel::HostPtr(va)); };
    return r32(0x557A58) != 0 && int32_t(r32(0x53BFE4)) <= 1;
}

namespace xapi {
extern bool g_dashboard_quits;  // sdk/runtime/xdk/xapi.cpp
}

void RiddickRecompMenuInit() {
    xapi::g_dashboard_quits = true;  // the main menu's Quit Game runs the engine's quit, which leaves for the dashboard
    kernel::g_redirect_file = Redirect;
    d3d::g_frame_waiting = FrameWaiting;
}

// CMWnd_CubeOptionButton's message handler (message in the first argument: type at +0, key at +8). Left and right
// step the option and run option_update, at once or deferred, so the step is noted before the handler runs.
X86_EXTERN_FUNC(__imp__sub_001BC4A0);
X86_FUNC(sub_001BC4A0) {
    constexpr uint32_t kKeyMessage = 3, kLeft = 226, kRight = 227;
    uint32_t message = kernel::R32(ctx.esp + 4);
    if (message && kernel::R32(message) == kKeyMessage) {
        uint32_t key = kernel::R32(message + 8) & 0x1FF;
        if (key == kLeft || key == kRight) g_stepped = true;
    }
    __imp__sub_001BC4A0(ctx, base);
}

// The menus' character writer. The first page's note starts with a small "Mode:" from the page's file: once the game
// has laid that out, the page it is on is known and the host writes the rest.
X86_EXTERN_FUNC(__imp__sub_001BD740);
X86_FUNC(sub_001BD740) {
    bool whole = false;
    if (!g_writing) {
        uint32_t row = ctx.ecx, col = ctx.eax, menu = kernel::R32(ctx.esp + 4), ch = kernel::R32(ctx.esp + 8) & 0xFFFF;
        uint32_t tiny = kernel::R32(ctx.esp + 0xC);
        int kind = -1;
        for (int k = 0; k < kNoteKinds; k++)
            if (ch == uint32_t(kNotes[k].mark[0]) && row + kNotes[k].rows <= 20) kind = k;
        if (tiny && kind >= 0 && menu && col < 40) {
            g_seen.kind = kind;
            g_seen.menu = menu;
            g_seen.vtable = kernel::R32(menu);
            g_seen.row = row;
            g_seen.col = col;
            g_seen.tiny = tiny;
            g_seen.flags = kernel::R32(ctx.esp + 0x10) & 0xFF;
            std::memcpy(g_seen.blank, kernel::HostPtr(menu + kCells + row * 20 * kCellSize), sizeof(g_seen.blank));
            g_seen_chars = 1;
        } else if (g_seen_chars && menu == g_seen.menu && row == g_seen.row && col == g_seen.col + g_seen_chars &&
                   ch == uint32_t(kNotes[g_seen.kind].mark[g_seen_chars])) {
            whole = ++g_seen_chars == int(std::strlen(kNotes[g_seen.kind].mark));
        } else {
            g_seen_chars = 0;
        }
    }
    __imp__sub_001BD740(ctx, base);
    if (whole) {
        g_seen_chars = 0;
        Note& note = g_notes[g_seen.kind];
        note = g_seen;
        note.first = kernel::R16(NoteCell(note) + 2 + (note.col & 1) * 2);
        LOGI("recomp menu: %s note on menu %08X, row %u, column %u", kNotes[note.kind].mark, note.menu, note.row, note.col);
        WriteNote(ctx);
    }
}

// option_update: the engine applies its options, then the host its own
X86_EXTERN_FUNC(__imp__sub_0001A900);
X86_FUNC(sub_0001A900) {
    uint32_t self = ctx.ecx;
    __imp__sub_0001A900(ctx, base);
    X86Context kept = ctx;
    Sync(ctx, self);
    ctx = kept;
}

// The player's object answers message 0x24 with the view it wants: a viewport's data at +0x28 of the message (0x13C
// bytes: +0 mode, +4 field of view in degrees, +0x54 changed). The game asks for 80 degrees in play (90 in the
// opening scene); the setting scales what it asks for.
constexpr float kGameFov = 80.0f;

X86_EXTERN_FUNC(__imp__sub_00170B30);
X86_FUNC(sub_00170B30) {
    uint32_t message = kernel::R32(ctx.esp + 4);
    bool view = message && kernel::R32(message) == 0x24 && kernel::R32(message + 0x28) && kernel::R32(message + 0x2C) == 0x13C;
    uint32_t vp = view ? kernel::R32(message + 0x28) : 0;
    __imp__sub_00170B30(ctx, base);
    if (!vp || !ctx.eax || kernel::R32(vp) != 0) return;
    uint32_t bits = kernel::R32(vp + 4);
    float f;
    std::memcpy(&f, &bits, 4);
    if (g_fov == uint32_t(kGameFov) || !(f > 1.0f)) return;
    f = std::min(f * float(std::clamp(int(g_fov), 50, 140)) / kGameFov, 160.0f);
    std::memcpy(&bits, &f, 4);
    kernel::W32(vp + 4, bits);
}
