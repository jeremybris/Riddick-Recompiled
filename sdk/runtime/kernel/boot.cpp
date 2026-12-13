#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <fstream>

#include "app/app.h"
#include "kernel/kernel.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <filesystem>
#include <linux/close_range.h>
#endif
#include "xbe/xbe.h"

namespace dispatch {
void Init();
uint32_t EntryPoint();
uint32_t KernelThunkAddress(uint32_t ordinal);
}  // namespace dispatch

namespace xnet {
void CloseSockets();  // xdk/xnet.cpp
}

namespace kernel {

uint8_t* g_base = nullptr;
std::string g_launch_file;

namespace {
uint32_t g_saved_data = 0;
bool g_mark = false, g_kept_marked = false;
std::string g_picture, g_kept_picture;  // the last picture the title showed, raw path string with its terminator
constexpr uint32_t kPersistMagic = 0x50535044;  // "DPSP"

std::string PersistFile() { return g_launch_file.substr(0, g_launch_file.find_last_of("/\\") + 1) + "display.bin"; }

// surface header (Common, Data, Lock, Format, Size) then the pixels at +0x40, as the XDK lays out its persisted copy
void LoadPersistedDisplay() {
    std::ifstream f(PersistFile(), std::ios::binary);
    uint32_t head[7] = {};
    if (!f.read(reinterpret_cast<char*>(head), sizeof head) || head[0] != kPersistMagic || !head[4] || head[4] > 0x800000 ||
        head[6] > 1040)
        return;
    uint32_t block = mem::AllocContiguous(0x40 + head[4], 0, 0xFFFFFFFF, 0x1000);
    if (!block || !f.read(static_cast<char*>(HostPtr(block + 0x40)), head[4])) return;
    g_kept_picture.resize(head[6]);
    if (!f.read(g_kept_picture.data(), head[6])) g_kept_picture.clear();
    W32(block, (head[1] & 0xFFFF0000) | 1);
    W32(block + 4, mem::PhysicalFromVirtual(block + 0x40));
    W32(block + 8, 0);
    W32(block + 0xC, head[2]);
    W32(block + 0x10, head[3]);
    g_saved_data = block;
    g_kept_marked = head[5] != 0;
    LOGI("boot: display kept from the previous run, %u bytes%s", head[4], g_kept_marked ? ", marked" : "");
}
}  // namespace

void SavePersistedDisplay(uint32_t common, uint32_t format, uint32_t size, const void* pixels, uint32_t bytes) {
    if (FILE* f = std::fopen(PersistFile().c_str(), "wb")) {
        uint32_t head[7] = {kPersistMagic, common, format, size, bytes, g_mark, uint32_t(g_picture.size())};
        std::fwrite(head, sizeof head, 1, f);
        std::fwrite(pixels, 1, bytes, f);
        std::fwrite(g_picture.data(), 1, g_picture.size(), f);
        std::fclose(f);
    }
}

void MarkPersistedDisplay() { g_mark = true; }
bool KeptDisplayMarked() { return g_kept_marked; }
void SetShownPicture(std::string path) { g_picture = std::move(path); }
const std::string& KeptPicture() { return g_kept_picture; }

uint32_t SavedDataAddress() { return g_saved_data; }
void SetSavedDataAddress(uint32_t surface) { g_saved_data = surface; }
const xbe::Image* g_image = nullptr;
static xbe::Image g_xbe;

bool Boot(std::vector<uint8_t> xbe, const std::string& xbe_name, const std::string& game_dir, const std::string& data_dir) {
    if (!mem::Init()) return false;
    g_base = mem::Base();

    std::string err;
    if (!g_xbe.Parse(std::move(xbe), err)) {
        LOGE("boot: %s: %s", xbe_name.c_str(), err.c_str());
        return false;
    }
    g_image = &g_xbe;
    const xbe::Image& img = g_xbe;
    if (img.entry != dispatch::EntryPoint()) {
        LOGE("boot: %s entry %08X does not match the recompiled entry %08X, wrong executable", xbe_name.c_str(), img.entry,
             dispatch::EntryPoint());
        return false;
    }
    LOGI("boot: title %08X, entry %08X, %zu sections", img.title_id, img.entry, img.sections.size());
    for (auto& l : img.libraries) LOGI("boot: library %-8s %u.%u.%u", l.name.c_str(), l.major, l.minor, l.build);

    mem::ReserveImage(img.base, img.image_size);
    std::memcpy(g_base + img.base, img.file.data(), std::min<size_t>(img.header_size, img.file.size()));
    // XBE header 0x120 points at the section headers, 56 bytes each, +0x18 is the reference count that marks one loaded
    uint32_t sec_hdr = img.U32(0x120);
    for (size_t i = 0; i < img.sections.size(); i++) {
        auto& s = img.sections[i];
        if (!(s.flags & xbe::kPreload)) continue;
        std::memcpy(g_base + s.va, img.file.data() + s.raw, std::min(s.rsize, s.vsize));
        W32(sec_hdr + uint32_t(i) * 56 + 0x18, 1);
    }
    if (app::kGame.loaded) app::kGame.loaded();

    InitKernelData();
    dispatch::Init();

    uint32_t missing = 0;
    for (uint32_t slot = img.kernel_thunk;; slot += 4) {
        uint32_t v = R32(slot);
        if (!v) break;
        uint32_t ord = v & 0x7FFFFFFF;  // high bit flags an import by ordinal
        uint32_t data = DataAddress(ord);
        W32(slot, data ? data : dispatch::KernelThunkAddress(ord));
        if (!HasExport(ord)) {
            LOGW("boot: kernel import %u (%s) has no implementation", ord, ExportName(ord));
            missing++;
        }
    }
    LOGI("boot: kernel imports resolved, %u missing", missing);

    MountDefaults(game_dir, data_dir);

    // a quick reboot into this title left its launch data page behind
    g_launch_file = data_dir + "/launch.bin";
    std::ifstream lf(g_launch_file, std::ios::binary);
    if (lf) {
        uint32_t page = mem::AllocContiguous(0x1000, 0, 0xFFFFFFFF, 0x1000);
        lf.read(static_cast<char*>(HostPtr(page)), 0x1000);
        lf.close();
        std::remove(g_launch_file.c_str());
        W32(g_launch_data_page_va, page);
        LOGI("boot: launch data from the previous run, type %u", R32(page));
        LoadPersistedDisplay();
    }
    std::remove(PersistFile().c_str());

    uint32_t tls = 0;
    if (img.tls_addr) tls = ((img.tls.data_end - img.tls.data_start + img.tls.zero_fill + 15) & ~15u) + 4;
    ThreadRef t = CreateThread(std::max<uint32_t>(img.stack_commit, 0x10000), tls, 0, img.entry, 0, false);
    StartThread(t);
    return true;
}

const char* ImageExe(std::string xbe_path) {
    for (char& c : xbe_path) c = char(std::tolower(uint8_t(c)));
    // Xbox paths ignore case; a row keeps the xbe's own name, which the code DLL and config lookups compare exactly
    for (auto& [xbe, exe] : app::kGame.images) {
        std::string name = xbe;
        for (char& c : name) c = char(std::tolower(uint8_t(c)));
        size_t n = name.size();
        if (xbe_path.size() >= n && xbe_path.compare(xbe_path.size() - n, n, name) == 0 &&
            (xbe_path.size() == n || xbe_path[xbe_path.size() - n - 1] == '\\' || xbe_path[xbe_path.size() - n - 1] == ';'))
            return exe;
    }
    return nullptr;
}

std::wstring HandoverEvent(unsigned long process) {
    return L"Local\\" + std::wstring(app::kGame.name) + L"Handover-" + std::to_wstring(process);
}

#ifdef _WIN32
namespace {

constexpr wchar_t kWindowArgument[] = L" --window ";

// the arguments without one an earlier launch gave, " --name value"
std::wstring WithoutArgument(std::wstring args, const wchar_t* name) {
    size_t at = args.find(name);
    if (at == std::wstring::npos) return args;
    size_t end = args.find(L' ', at + std::wcslen(name));
    return args.erase(at, end == std::wstring::npos ? std::wstring::npos : end - at);
}

// the window's place, so the next instance opens on the same monitor (app/main.cpp)
std::wstring WindowArgument() {
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT r;
    if (!hwnd || IsIconic(hwnd) || !GetWindowRect(hwnd, &r)) return L"";
    std::wstring rect = std::to_wstring(r.left) + L"," + std::to_wstring(r.top) + L"," + std::to_wstring(r.right) +
                        L"," + std::to_wstring(r.bottom);
    return kWindowArgument + rect;
}

}  // namespace

void Relaunch(const char* exe) {
    logx::Flush();
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring path = self;
    path = path.substr(0, path.find_last_of(L'\\') + 1) + std::wstring(exe, exe + std::strlen(exe)) + L".exe";
    // the command line keeps its arguments (--instance) behind the new executable
    std::wstring line = GetCommandLineW();
    size_t args = line[0] == L'"' ? line.find(L'"', 1) + 1 : line.find(L' ');
    std::wstring rest = args == std::wstring::npos ? L"" : WithoutArgument(line.substr(args), kWindowArgument);
    line = L"\"" + path + L"\"" + rest + WindowArgument();
    if (line.find(L"--relaunched") == std::wstring::npos) line += L" --relaunched";  // no boot splash again
    // this process lives on through the handover: the new one binds the same ports
    xnet::CloseSockets();
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        // this window stays up until the new instance shows its first frames (HandoverEvent), so no gap shows
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, HandoverEvent(pi.dwProcessId).c_str());
        AllowSetForegroundWindow(pi.dwProcessId);
        g_relaunching = true;
        ResumeThread(pi.hThread);
        HANDLE wait[] = {ready, pi.hProcess};
        if (ready) WaitForMultipleObjects(2, wait, FALSE, 15000);
        if (ready) ::CloseHandle(ready);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    } else {
        LOGE("relaunch: cannot start %s.exe (%lu)", exe, GetLastError());
    }
    std::_Exit(0);
}
#else
namespace {

constexpr char kWindowArgument[] = "--window";

// the window's place as left,top,right,bottom, so the next instance opens on the same monitor (app/main.cpp)
std::string WindowRect() {
    SDL_Window* window = static_cast<SDL_Window*>(app::Window());
    int x, y, w, h;
    if (!window || (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) || !SDL_GetWindowPosition(window, &x, &y) ||
        !SDL_GetWindowSize(window, &w, &h))
        return {};
    return std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(x + w) + "," + std::to_string(y + h);
}

// Every descriptor but the standard three closes when the program is replaced: the log, the game's open files, the
// window's and the GPU's connections. Closing them here instead would pull them from under the threads still running.
void CloseFilesOnExec() {
    if (close_range(3, ~0u, CLOSE_RANGE_CLOEXEC) == 0) return;
    // a kernel before 5.11: one by one
    std::vector<int> fds;
    if (DIR* d = opendir("/proc/self/fd")) {
        while (dirent* e = readdir(d))
            if (int fd = std::atoi(e->d_name); fd > 2 && fd != dirfd(d)) fds.push_back(fd);
        closedir(d);
    }
    for (int fd : fds) {
        int flags = fcntl(fd, F_GETFD);
        if (flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

}  // namespace

// Linux: the program is started again in this process's place (execv), under the same process id, so whoever started
// the game sees one run. This instance's window goes as the new one starts up; nothing is handed over
// (app/handover.cpp).
void Relaunch(const char* exe) {
    logx::Flush();
    std::error_code ec;
    std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
    std::filesystem::path path = self.parent_path() / exe;
    if (ec || !std::filesystem::exists(path, ec)) path = "/proc/self/exe";  // one image under another name: itself
    // the command line keeps its arguments (--instance) behind the new executable
    std::vector<std::string> args;
    if (FILE* f = std::fopen("/proc/self/cmdline", "rb")) {
        std::string all, arg;
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) all.append(buf, n);
        std::fclose(f);
        for (char c : all) {
            if (c) {
                arg += c;
                continue;
            }
            args.push_back(std::move(arg));
            arg.clear();
        }
        if (!arg.empty()) args.push_back(std::move(arg));
    }
    std::vector<std::string> line{path.string()};
    bool relaunched = false;
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i] == kWindowArgument) {  // the one an earlier launch gave, with its value
            i++;
            continue;
        }
        if (args[i].compare(0, sizeof(kWindowArgument), std::string(kWindowArgument) + "=") == 0) continue;
        relaunched = relaunched || args[i] == "--relaunched";
        line.push_back(args[i]);
    }
    if (std::string rect = WindowRect(); !rect.empty()) {
        line.push_back(kWindowArgument);
        line.push_back(rect);
    }
    if (!relaunched) line.push_back("--relaunched");  // no boot splash again
    std::vector<char*> argv;
    for (std::string& a : line) argv.push_back(a.data());
    argv.push_back(nullptr);
    // the new instance binds the same ports
    xnet::CloseSockets();
    g_relaunching = true;
    CloseFilesOnExec();
    execv(path.c_str(), argv.data());
    LOGE("relaunch: cannot start %s (%d)", path.string().c_str(), errno);
    logx::Flush();
    std::_Exit(0);
}
#endif

void Shutdown(int code) {
    LOGR("Exit (%d)", code);
    logx::Flush();
    std::_Exit(code);
}

}  // namespace kernel
