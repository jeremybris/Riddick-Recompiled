// app/game_code.cpp for Linux. The recompiled game code is built on the player's PC, so a release carries none of it:
// xbe_recomp translates each xbe of GameInfo::images to C++, clang compiles that and links it into <exe>.so, which
// cpu/dispatch.cpp opens. The first start does this behind a progress window. Finished objects are kept, so a closed
// window or a crash loses only the files in progress and the next start carries on.
//
// xbe_recomp comes with the executable, in the compiler folder. Clang does too when a release put it there
// (compiler/llvm, with clang and ld.lld in bin and their libraries in lib); else the system's is used.
//
// How the two halves find each other: the executable exports all its symbols, and the code's calls into the runtime
// are left undefined in the .so for the loader to find there. A recompiled function is the weak name sub_X over its
// body __imp__sub_X. The link binds every call between them directly (-Bsymbolic-functions) except the functions
// the executable overrides, which are named in a dynamic list so the loader finds the executable's first.
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string_view>
#include <thread>

#include <SDL3/SDL.h>
#include <toml++/toml.hpp>

#include "app/app.h"
#include "core/input.h"
#include "core/log.h"
#include "hook_exports.h"
#include "image_symbols.h"
#include "kernel/disc.h"
#include "xbe/xbe.h"

extern const char kImageSha1[];  // the xbe recompiled into this executable, written by CMake

namespace dispatch {
bool Load(const std::filesystem::path& dll);  // cpu/dispatch.cpp
}

namespace app {

namespace {

namespace fs = std::filesystem;

// an executable and the xbe recompiled into it, from GameInfo::images, with the config that names that xbe
struct Image {
    std::string exe;
    std::string xbe;
    fs::path config;
};

// as the Windows build compiles it, for a shared object
const char* const kClangFlags[] = {"-std=c++20", "-O2", "-march=x86-64-v2", "-fno-strict-aliasing", "-DNDEBUG",
                                   "-DX86_GAME_CODE", "-nostdinc", "-nostdinc++", "-fPIC", "-w"};
constexpr uint64_t kJobMemory = 512ull << 20;  // a compiler's peak on the biggest file is about half of this
constexpr uint64_t kDiskNeeded = 1ull << 30;    // both images' sources, objects and libraries, with room to spare

enum class Stage { Translating, Compiling, Linking, Ready };

// written by the build thread, read by the window
struct Progress {
    std::atomic<Stage> stage{Stage::Translating};
    std::atomic<uint64_t> bytes_done{0};
    std::atomic<uint64_t> bytes_total{0};
    std::atomic<uint32_t> files_done{0};
    std::atomic<uint32_t> files_total{0};
    std::atomic<uint32_t> first_wave{1};  // files compiled before the time left is worth showing
    std::atomic<int64_t> compile_start{0};  // steady clock ms
    std::atomic<bool> cancel{false};
};

Progress g_progress;
std::string g_failure;  // the step that failed, written by the build thread before it ends
bool g_start = false;   // the player picked Start once the game was ready
bool g_delete_compiler = false;  // ticked on the ready page
uint64_t g_compiler_bytes = 0;

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string Utf8(const wchar_t* text) { return fs::path(text).string(); }

fs::path CompilerDir() { return ExeDir() / "compiler"; }

// a tool of the build: the one a release brings in compiler/llvm/bin, else the first of these names on the PATH;
// empty when there is none
fs::path FindTool(std::initializer_list<std::string> names) {
    std::error_code ec;
    for (const std::string& name : names)
        if (fs::path own = CompilerDir() / "llvm" / "bin" / name; fs::is_regular_file(own, ec)) return own;
    std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
    for (const std::string& name : names) {
        for (size_t at = 0; at <= path.size();) {
            size_t end = std::min(path.find(':', at), path.size());
            fs::path file = fs::path(path.substr(at, end - at)) / name;
            if (end > at && ::access(file.c_str(), X_OK) == 0 && fs::is_regular_file(file, ec)) return file;
            at = end + 1;
        }
    }
    return {};
}

// the newest first: a distribution names them by version beside, or in place of, the plain name
std::initializer_list<std::string> kClangNames = {"clang",    "clang-22", "clang-21", "clang-20", "clang-19",
                                                  "clang-18", "clang-17", "clang-16", "clang-15", "clang-14"};
std::initializer_list<std::string> kLldNames = {"ld.lld",    "ld.lld-22", "ld.lld-21", "ld.lld-20", "ld.lld-19",
                                                "ld.lld-18", "ld.lld-17", "ld.lld-16", "ld.lld-15", "ld.lld-14"};
fs::path Clang() { return FindTool(kClangNames); }
fs::path Recompiler() { return CompilerDir() / "xbe_recomp"; }

uint32_t EntryOf(const std::vector<uint8_t>& xbe) {
    xbe::Image image;
    std::string error;
    return image.Parse(xbe, error) ? image.entry : 0;
}

// the config in compiler/config whose [xbe] path is this xbe; an included one has no path. Releases of one xbe each
// have a config, told apart by the entry point xbe_symbols wrote into it.
fs::path ConfigFor(const std::string& xbe, const std::vector<uint8_t>& data = {}) {
    uint32_t entry = data.empty() ? 0 : EntryOf(data);
    fs::path first;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(CompilerDir() / "config", ec)) {
        try {
            toml::table t = toml::parse_file(e.path().string());
            std::string path = t["xbe"]["path"].value_or(std::string());
            std::replace(path.begin(), path.end(), '\\', '/');
            if (fs::path(path).filename() != xbe) continue;
            if (entry && t["xbe"]["entry"].value_or(int64_t(0)) == entry) return e.path();
            if (first.empty()) first = e.path();
        } catch (const toml::parse_error&) {
        }
    }
    return first;
}

std::vector<Image> Images() {
    std::vector<Image> images;
    for (auto& [xbe, exe] : kGame.images) images.push_back({exe, xbe, ConfigFor(xbe)});
    return images;
}

// with the game's data moved (DataDir), the translated code and the library go there too: an update replaces the
// release's own folders
fs::path WorkDir(const Image& image) { return (DataMoved() ? CacheDir() : CompilerDir()) / "work" / image.exe; }
fs::path BuildDir() { return DataMoved() ? DataDir() / "build" : ExeDir(); }
// a line for a launcher's setup step
void Say(const std::string& line) { Print(Wide(line)); }
fs::path CodeLibrary(const Image& image) { return BuildDir() / (image.exe + ".so"); }
// beside the library, so deleting the compiler folder keeps it
fs::path StampFile(const Image& image) { return BuildDir() / (image.exe + "_built.txt"); }
fs::path CompileLog() { return DataDir() / "logs" / "compile.log"; }

// keeps the failed step for the message the player sees; false, to return
bool RecordFailure(const std::string& what) {
    g_failure = what;
    LOGE("Game code: %s", what.c_str());
    return false;
}

// an image to build, with what its finished library is stamped with
struct Target {
    const Image* image = nullptr;
    std::vector<uint8_t> xbe;
    std::string stamp;
};

// a library serves the executable it was linked for, the xbe it was translated from and the compiler that made it
bool StampFor(const Image& image, const std::vector<uint8_t>& xbe, std::string& stamp) {
    struct stat exe {};
    if (::stat((ExeDir() / image.exe).c_str(), &exe) != 0) return false;
    uint64_t time = uint64_t(exe.st_mtim.tv_sec) * 1000000000ull + uint64_t(exe.st_mtim.tv_nsec);
    stamp = std::to_string(exe.st_size) + " " + std::to_string(time) + " " + Sha1(xbe);
    return true;
}

bool Current(const Target& target) {
    std::error_code ec;
    if (!fs::is_regular_file(CodeLibrary(*target.image), ec)) return false;
    std::ifstream f(StampFile(*target.image));
    std::string line;
    return f && std::getline(f, line) && line == target.stamp;
}

// an image's xbe from the game in assets: the extracted file, else the mounted disc image
bool ReadXbe(const GameFiles& game, const char* name, std::vector<uint8_t>& out) {
    if (std::string_view(name) == IMAGE_XBE) {
        out = game.xbe;
        return true;
    }
    std::ifstream f(game.dir / name, std::ios::binary);
    if (f) {
        out.assign(std::istreambuf_iterator<char>(f), {});
        return true;
    }
    const kernel::Disc* disc = kernel::MountedDisc();
    return disc && disc->Load(name, out);
}

std::vector<Target> StaleTargets(const GameFiles& game, std::vector<Image>& images) {
    std::vector<Target> stale;
    for (Image& image : images) {
        Target target{&image};
        if (!ReadXbe(game, image.xbe.c_str(), target.xbe)) {
            LOGR("Game code: no %s in the game files, %s is not built", image.xbe.c_str(), image.exe.c_str());
            continue;
        }
        image.config = ConfigFor(image.xbe, target.xbe);
        if (!StampFor(image, target.xbe, target.stamp) || Current(target)) continue;
        stale.push_back(std::move(target));
    }
    return stale;
}

// a source to compile and the object it makes
struct Job {
    fs::path source;
    fs::path object;
    uint64_t bytes = 0;
};

uint32_t PartitionCount(const Image& image) {
    try {
        toml::table t = toml::parse_file(image.config.string());
        return uint32_t(t["xbe"]["partitions"].value_or(int64_t(0)));
    } catch (const toml::parse_error&) {
        return 0;
    }
}

// the newest of what every object of an image is built from besides its own source
fs::file_time_type SharedInputsTime(const Image& image) {
    std::error_code ec;
    fs::file_time_type newest = fs::last_write_time(WorkDir(image) / "x86_recomp_shared.h", ec);
    newest = std::max(newest, fs::last_write_time(Clang(), ec));
    for (auto& e : fs::recursive_directory_iterator(CompilerDir() / "include", ec))
        newest = std::max(newest, e.last_write_time(ec));
    return newest;
}

std::vector<std::string> ObjectNames(const Image& image) {
    std::vector<std::string> names{"x86_func_mapping"};
    for (uint32_t i = 0; i < PartitionCount(image); i++) names.push_back("x86_recomp." + std::to_string(i));
    return names;
}

// the image's sources whose object is missing or older than what it is built from
void AddJobs(const Image& image, std::vector<Job>& jobs) {
    fs::path work = WorkDir(image);
    fs::file_time_type shared = SharedInputsTime(image);
    for (const std::string& name : ObjectNames(image)) {
        Job job{work / (name + ".cpp"), work / (name + ".o")};
        std::error_code ec;
        job.bytes = fs::file_size(job.source, ec);
        fs::file_time_type built = fs::last_write_time(job.object, ec);
        if (!ec && built > shared && built > fs::last_write_time(job.source, ec)) continue;
        jobs.push_back(std::move(job));
    }
}

// compilers that run at once: one a logical processor, as many as the free memory holds
size_t Slots() {
    uint64_t available = 0;
    std::ifstream f("/proc/meminfo");
    for (std::string key; f >> key;) {
        uint64_t kb = 0;
        f >> kb;
        if (key == "MemAvailable:") available = kb << 10;
        f.ignore(256, '\n');
    }
    size_t by_memory = available ? size_t(available / kJobMemory) : 4;
    size_t by_cpu = size_t(std::max(1L, ::sysconf(_SC_NPROCESSORS_ONLN)));
    return std::clamp<size_t>(std::min(by_memory, by_cpu), 1, 64);
}

// starts and waits on the build's processes; cancelling, or this process ending, ends them all
class Processes {
public:
    Processes() { log_ = ::open(CompileLog().c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644); }
    ~Processes() {
        Cancel();
        if (log_ >= 0) ::close(log_);
    }

    // 0 when it did not start; its output goes to logs/compile.log
    pid_t Start(const std::vector<std::string>& command, const fs::path& dir) {
        std::vector<char*> argv;
        for (const std::string& a : command) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        std::string where = dir.string();
        // A release's own clang and lld bring the libraries they load (compiler/llvm/lib). The programs find the ones
        // they name themselves there, but those libraries name others, which only this variable reaches.
        std::vector<std::string> variables;
        fs::path bundled = CompilerDir() / "llvm";
        bool own = command[0].rfind((bundled / "bin").string() + "/", 0) == 0;
        for (char** e = environ; *e; e++)
            if (!own || std::strncmp(*e, "LD_LIBRARY_PATH=", 16) != 0) variables.push_back(*e);
        if (own) {
            const char* was = std::getenv("LD_LIBRARY_PATH");
            variables.push_back("LD_LIBRARY_PATH=" + (bundled / "lib").string() + (was && *was ? std::string(":") + was : ""));
        }
        std::vector<char*> envp;
        for (const std::string& v : variables) envp.push_back(const_cast<char*>(v.c_str()));
        envp.push_back(nullptr);
        pid_t pid = ::fork();
        if (pid == 0) {
            // its own group, so a cancel reaches what it starts too (clang's linker); gone with this process
            ::setpgid(0, 0);
            ::prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (log_ >= 0) {
                ::dup2(log_, STDOUT_FILENO);
                ::dup2(log_, STDERR_FILENO);
            }
            if (::chdir(where.c_str()) != 0) ::_exit(126);
            if (::nice(5) == -1) {
            }
            ::execve(argv[0], argv.data(), envp.data());
            ::_exit(127);
        }
        if (pid < 0) {
            LOGE("game code: could not start %s (%d)", command[0].c_str(), errno);
            return 0;
        }
        running_.push_back(pid);
        return pid;
    }

    // true once it has ended, with its exit code (1 when a signal ended it)
    bool Ended(pid_t pid, bool wait, int& code) {
        int status = 0;
        pid_t got = ::waitpid(pid, &status, wait ? 0 : WNOHANG);
        if (got == 0) return false;
        code = got == pid && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        running_.erase(std::remove(running_.begin(), running_.end(), pid), running_.end());
        return true;
    }

    // every process's exit code in codes; false when cancelled, which ends every process of the build
    bool WaitAll(const std::vector<pid_t>& processes, std::vector<int>& codes) {
        codes.assign(processes.size(), -1);
        for (size_t left = processes.size(); left;) {
            if (g_progress.cancel) return Cancel();
            for (size_t i = 0; i < processes.size(); i++)
                if (codes[i] < 0 && Ended(processes[i], false, codes[i])) left--;
            if (left) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return true;
    }

    bool Cancel() {
        for (pid_t pid : std::vector<pid_t>(running_)) {
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
            int code;
            Ended(pid, true, code);
        }
        return false;
    }

private:
    int log_ = -1;
    std::vector<pid_t> running_;
};

// xbe_recomp writes each image's C++ into its work folder, the images side by side
bool Translate(std::vector<Target>& targets, Processes& run) {
    std::vector<pid_t> processes;
    for (Target& target : targets) {
        fs::path work = WorkDir(*target.image);
        fs::path xbe = work / target.image->xbe;
        std::ofstream(xbe, std::ios::binary).write(reinterpret_cast<const char*>(target.xbe.data()), target.xbe.size());
        pid_t process = run.Start({Recompiler().string(), target.image->config.string(), xbe.string(), work.string(),
                                   "--xdk", (CompilerDir() / "xdk").string()},
                                  work);
        if (!process) return RecordFailure("xbe_recomp could not be started.");
        processes.push_back(process);
    }
    std::vector<int> codes;
    if (!run.WaitAll(processes, codes)) return false;
    bool ok = true;
    for (size_t i = 0; i < processes.size(); i++) {
        if (codes[i] == 127) ok = RecordFailure("xbe_recomp could not be started. Extract the whole release again.");
        else if (codes[i]) ok = RecordFailure("Translating " + targets[i].image->xbe + " failed.");
    }
    return ok;
}

std::vector<std::string> CompileCommand(const Job& job, const fs::path& clang) {
    fs::path include = CompilerDir() / "include";
    std::vector<std::string> command{clang.string(), "-x", "c++"};
    command.insert(command.end(), std::begin(kClangFlags), std::end(kClangFlags));
    for (std::string a : {std::string("-isystem"), (include / "freestanding").string(), "-I" + include.string(),
                          std::string("-c"), job.source.filename().string(), std::string("-o"),
                          job.object.filename().string() + ".tmp"})
        command.push_back(std::move(a));
    return command;
}

// an object is written beside its final name and moved there once whole
bool FinishJob(const Job& job, int code) {
    std::string name = job.source.parent_path().filename().string() + "/" + job.source.filename().string();
    if (code == 127) return RecordFailure("clang could not be started.");
    if (code) return RecordFailure("Compiling " + name + " failed.");
    fs::path temp = job.object;
    temp += ".tmp";
    std::error_code ec;
    fs::rename(temp, job.object, ec);
    if (ec) return RecordFailure("Saving the compiled " + name + " failed.");
    g_progress.bytes_done += job.bytes;
    g_progress.files_done++;
    return true;
}

// the biggest files first, as many at once as Slots allows
bool Compile(std::vector<Job>& jobs, Processes& run) {
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.bytes > b.bytes; });
    size_t slots = Slots();
    fs::path clang = Clang();
    LOGR("Game code: compiling %zu files, %zu at a time, with %s", jobs.size(), slots, clang.string().c_str());
    for (const Job& job : jobs) g_progress.bytes_total += job.bytes;
    g_progress.files_total = uint32_t(jobs.size());
    g_progress.first_wave = uint32_t(std::min(slots, jobs.size()));
    g_progress.compile_start = NowMs();
    g_progress.stage = Stage::Compiling;

    std::vector<pid_t> running;
    std::vector<const Job*> running_jobs;
    size_t next = 0;
    while (next < jobs.size() || !running.empty()) {
        for (; running.size() < slots && next < jobs.size(); next++) {
            pid_t process = run.Start(CompileCommand(jobs[next], clang), jobs[next].source.parent_path());
            if (!process) {
                RecordFailure("clang could not be started.");
                return run.Cancel();
            }
            running.push_back(process);
            running_jobs.push_back(&jobs[next]);
        }
        if (g_progress.cancel) return run.Cancel();
        bool any = false;
        for (size_t i = 0; i < running.size();) {
            int code = 0;
            if (!run.Ended(running[i], false, code)) {
                i++;
                continue;
            }
            any = true;
            if (!FinishJob(*running_jobs[i], code)) return run.Cancel();
            running.erase(running.begin() + i);
            running_jobs.erase(running_jobs.begin() + i);
        }
        if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return true;
}

// The recompiled functions the executable has its own of, one name a line of the recompiler's exports.def as
// "__imp__<name>": the link leaves those to the loader, which finds the executable's.
bool WriteOverrides(const fs::path& work) {
    std::ifstream exports(work / "exports.def");
    if (!exports) return false;
    std::string list = "{\n";
    size_t count = 0;
    for (std::string line; std::getline(exports, line);) {
        size_t at = line.find("__imp__");
        if (at == std::string::npos) continue;
        std::string name = line.substr(at + 7);
        while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
        if (name.empty() || !::dlsym(RTLD_DEFAULT, name.c_str())) continue;
        list += "    " + name + ";\n";
        count++;
    }
    list += "};\n";
    std::ofstream(work / "overrides.list") << list;
    LOGR("Game code: %zu functions are the executable's own", count);
    return true;
}

// clang links the objects into the library, then the stamp says what it was built from
bool Link(const Target& target, Processes& run) {
    const Image& image = *target.image;
    fs::path work = WorkDir(image);
    if (!WriteOverrides(work)) return RecordFailure("The translated code is incomplete.");
    fs::path library = CodeLibrary(image);
    fs::path temp = library;
    temp += ".tmp";
    std::vector<std::string> command{Clang().string(), "-shared", "-nostdlib", "-Wl,-Bsymbolic-functions",
                                     "-Wl,--dynamic-list=overrides.list", "-Wl,--build-id=none"};
    // lld where there is one: the system's own linker takes minutes over this many symbols
    if (fs::path lld = FindTool(kLldNames); !lld.empty()) command.push_back("--ld-path=" + lld.string());
    command.push_back("-o");
    command.push_back(temp.string());
    for (const std::string& name : ObjectNames(image)) command.push_back(name + ".o");
    std::vector<pid_t> process{run.Start(command, work)};
    if (!process[0]) return RecordFailure("clang could not be started.");
    std::vector<int> codes;
    if (!run.WaitAll(process, codes)) return false;
    std::string name = library.filename().string();
    if (codes[0]) return RecordFailure("Linking " + name + " failed.");
    std::error_code ec;
    fs::rename(temp, library, ec);  // in one step: a running game keeps the library it opened
    if (ec) return RecordFailure("Saving " + name + " failed.");
    std::ofstream(StampFile(image)) << target.stamp << "\n";
    return true;
}

bool Build(std::vector<Target>& targets) {
    Processes run;
    // the old stamp goes first, so a build cut short never passes for a finished one
    for (const Target& target : targets) {
        std::error_code ec;
        fs::remove(StampFile(*target.image), ec);
    }
    if (!Translate(targets, run)) return false;
    std::vector<Job> jobs;
    for (const Target& target : targets) AddJobs(*target.image, jobs);
    if (!Compile(jobs, run)) return false;
    g_progress.stage = Stage::Linking;
    for (const Target& target : targets)
        if (!Link(target, run)) return false;
    return true;
}

// what stops a build before it starts, for the player to fix; empty when nothing does
std::string Blocker(const std::vector<Target>& targets) {
    const char* missing = "The compiler folder is missing files. Extract the whole release again, then start the game.";
    std::error_code ec;
    if (!fs::exists(Recompiler(), ec)) return missing;
    if (Clang().empty())
        return "Preparing the game needs the Clang compiler, which was not found. Install it with your system's "
               "package manager (the packages are usually named clang and lld), then start the game again.";
    for (const Target& target : targets) {
        if (target.image->config.empty()) return missing;
        fs::create_directories(WorkDir(*target.image), ec);
        if (!ec) fs::create_directories(BuildDir(), ec);
        if (!ec) fs::create_directories(CompileLog().parent_path(), ec);
        if (ec) return "The game's folder cannot be written to. Move it somewhere you can write to, such as your home folder.";
    }
    fs::space_info space = fs::space(WorkDir(*targets[0].image), ec);
    if (!ec && space.available < kDiskNeeded) return "Preparing the game needs 1 GB of free space on the drive it is on.";
    return {};
}

std::string StageText() {
    switch (g_progress.stage.load()) {
        case Stage::Translating:
            return "Translating the game's code";
        case Stage::Compiling:
            return "Compiling the game's code, file " +
                   std::to_string(std::min(g_progress.files_done + 1, g_progress.files_total.load())) + " of " +
                   std::to_string(g_progress.files_total);
        case Stage::Linking:
            return "Linking the game's code";
        default:
            return "Start the game now?";
    }
}

// from the rate the files compiled so far went at, once every compiler has finished one
std::string TimeLeftText() {
    if (g_progress.stage != Stage::Compiling) return {};
    uint64_t done = g_progress.bytes_done;
    if (g_progress.files_done < g_progress.first_wave || !done) return "Working out the time left";
    double elapsed = double(NowMs() - g_progress.compile_start);
    double left = elapsed * double(g_progress.bytes_total - done) / double(done);
    int minutes = int(left / 60000.0 + 0.5);
    if (minutes < 1) return "Less than a minute left";
    return "About " + std::to_string(minutes) + (minutes == 1 ? " minute left" : " minutes left");
}

float Fraction() {
    switch (g_progress.stage.load()) {
        case Stage::Translating:
            return 0.0f;
        case Stage::Compiling:
            return g_progress.bytes_total ? float(g_progress.bytes_done) / float(g_progress.bytes_total) : 0.0f;
        default:
            return 1.0f;
    }
}

// The window is drawn with SDL's software renderer and its built in 8 pixel font, in units of that font's pixels
// scaled up for the display.
constexpr float kWidth = 500, kHeight = 112, kUnit = 10, kGlyph = 8;
constexpr SDL_Color kBackground{10, 11, 10, 255}, kText{227, 232, 219, 255}, kDim{145, 153, 138, 255},
    kBarEmpty{28, 33, 26, 255}, kBarFull{145, 158, 130, 255};

// top to bottom: a heading, the stage, the bar, then the percentage and time left, or the buttons once ready
struct Layout {
    SDL_FRect heading{kUnit, kUnit, kWidth - 2 * kUnit, 2 * kUnit};
    SDL_FRect stage{kUnit, 3 * kUnit, kWidth - 2 * kUnit, 2 * kUnit};
    SDL_FRect bar{kUnit, 5.5f * kUnit, kWidth - 2 * kUnit, kUnit};
    SDL_FRect bottom{kUnit, 7.5f * kUnit, kWidth - 2 * kUnit, 2.5f * kUnit};
    SDL_FRect exit{kWidth - 9 * kUnit, 7.5f * kUnit, 8 * kUnit, 2.5f * kUnit};
    SDL_FRect start{kWidth - 20 * kUnit, 7.5f * kUnit, 10 * kUnit, 2.5f * kUnit};
    SDL_FRect delete_toggle{kUnit, 7.5f * kUnit, kWidth - 22 * kUnit, 2.5f * kUnit};
};

struct Window {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    float scale = 2;
};

void Fill(const Window& w, const SDL_FRect& box, SDL_Color c) {
    SDL_SetRenderDrawColor(w.renderer, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(w.renderer, &box);
}

// align: -1 left, 0 centre, 1 right, in the row and centred in its height
void Line(const Window& w, const SDL_FRect& row, const std::string& text, SDL_Color c, int align) {
    float width = float(text.size()) * kGlyph;
    float x = align < 0 ? row.x : align > 0 ? row.x + row.w - width : row.x + (row.w - width) / 2;
    SDL_SetRenderDrawColor(w.renderer, c.r, c.g, c.b, c.a);
    SDL_RenderDebugText(w.renderer, x, row.y + (row.h - kGlyph) / 2, text.c_str());
}

void Paint(const Window& w) {
    Layout l;
    bool ready = g_progress.stage == Stage::Ready;
    SDL_SetRenderScale(w.renderer, w.scale, w.scale);
    SDL_SetRenderDrawColor(w.renderer, kBackground.r, kBackground.g, kBackground.b, 255);
    SDL_RenderClear(w.renderer);
    Line(w, l.heading, ready ? "The game is ready." : "Preparing the game for this PC. This only happens once.", kText, -1);
    Line(w, l.stage, StageText(), kDim, -1);
    Fill(w, l.bar, kBarEmpty);
    SDL_FRect filled = l.bar;
    filled.w *= Fraction();
    Fill(w, filled, kBarFull);
    if (ready) {
        // the ready page's buttons, with the controller button that presses each
        Fill(w, l.start, kBarFull);
        Line(w, l.start, "Start (A)", kBackground, 0);
        Fill(w, l.exit, kBarEmpty);
        Line(w, l.exit, "Exit (B)", kText, 0);
        SDL_FRect box{l.delete_toggle.x, l.delete_toggle.y + (l.delete_toggle.h - kUnit) / 2, kUnit, kUnit};
        Fill(w, box, kBarEmpty);
        if (g_delete_compiler) Fill(w, {box.x + 2.5f, box.y + 2.5f, box.w - 5, box.h - 5}, kBarFull);
        SDL_FRect label = l.delete_toggle;
        label.x += kUnit * 1.5f;
        Line(w, label, "Delete the compiler, " + std::to_string(g_compiler_bytes >> 20) + " MB (X)", kText, -1);
    } else {
        Line(w, l.bottom, std::to_string(int(Fraction() * 100.0f)) + "%", kDim, -1);
        Line(w, l.bottom, TimeLeftText(), kDim, 1);
    }
    SDL_RenderPresent(w.renderer);
}

// what the compiler folder holds, shown beside the delete box
uint64_t CompilerBytes() {
    uint64_t bytes = 0;
    std::error_code ec;
    for (auto& e : fs::recursive_directory_iterator(CompilerDir(), ec))
        if (e.is_regular_file(ec)) bytes += e.file_size(ec);
    return bytes;
}

// the game runs from the library alone; a later release brings the compiler folder again
void DeleteCompiler() {
    std::error_code ec;
    fs::remove_all(CompilerDir(), ec);
    if (ec) LOGE("Game code: deleting the compiler folder failed: %s", ec.message().c_str());
    else LOGR("Game code: compiler folder deleted");
}

// the last lines of logs/compile.log, where a compiler's error is
std::string CompileLogTail() {
    constexpr size_t kTailBytes = 1500;
    std::ifstream f(CompileLog(), std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamoff size = f.tellg();
    std::streamoff start = size > std::streamoff(kTailBytes) ? size - std::streamoff(kTailBytes) : 0;
    std::string tail(size_t(size - start), '\0');
    f.seekg(start);
    f.read(tail.data(), std::streamsize(tail.size()));
    if (start) tail.erase(0, tail.find('\n') + 1);  // from a whole line
    return tail;
}

std::string FailureText() {
    std::string text = "Preparing the game failed. " + g_failure;
    if (std::string tail = CompileLogTail(); !tail.empty()) text += "\n\nThe last lines of the log:\n\n" + tail;
    return text + "\n\nThe full details are in logs/compile.log.";
}

// centred on the primary display and sized for its scale; false where no window can be opened (no display)
bool OpenWindow(Window& w) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
    float display = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    w.scale = 2 * (display > 0 ? display : 1);
    std::string title = Utf8(kGame.title);
    w.window = SDL_CreateWindow(title.c_str(), int(kWidth * w.scale / (display > 0 ? display : 1)),
                                int(kHeight * w.scale / (display > 0 ? display : 1)), SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (w.window) w.renderer = SDL_CreateRenderer(w.window, "software");
    if (!w.renderer) {
        if (w.window) SDL_DestroyWindow(w.window);
        w.window = nullptr;
        return false;
    }
    // the font's pixels to the window's, whatever size the desktop gave it
    int pixels = 0;
    SDL_GetWindowSizeInPixels(w.window, &pixels, nullptr);
    if (pixels > 0) w.scale = float(pixels) / kWidth;
    return true;
}

bool Inside(const SDL_FRect& box, float x, float y) { return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h; }

// Progress on standard output, as --prepare gives a launcher, for a build with no window: translating is short and
// linking shorter, so the bar is the compiling.
void SayProgress(std::string& last, int64_t& said) {
    Stage stage = g_progress.stage;
    float fraction = stage == Stage::Translating ? 0.01f : stage == Stage::Compiling ? 0.03f + 0.94f * Fraction() : 0.98f;
    char number[16];
    std::snprintf(number, sizeof(number), "%.2f", fraction);
    std::string line = std::string("progress ") + number + " " + StageText();
    if (line != last || NowMs() - said > 30000) {  // a line now and then even when nothing moved
        Say(line);
        last = line;
        said = NowMs();
    }
}

bool BuildSilently(std::vector<Target>& targets) {
    if (std::string blocker = Blocker(targets); !blocker.empty()) {
        Say(blocker);
        return false;
    }
    std::atomic<bool> finished{false};
    bool ok = false;
    std::thread worker([&] {
        ok = Build(targets);
        finished = true;
    });
    std::string last;
    int64_t said = 0;
    while (!finished) {
        SayProgress(last, said);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    worker.join();
    if (ok) {
        Say("progress 1 The game is ready");
        return true;
    }
    // the reason last: a launcher shows the last lines
    if (std::string tail = CompileLogTail(); !tail.empty()) Say(tail);
    Say("Preparing the game failed. " + g_failure + " The full details are in logs/compile.log.");
    return false;
}

// The build on its own thread, the window on this one; false when it failed, the player stopped it, or chose Exit.
// Once ready: Start or Enter starts the game, Exit, Escape or the close button leaves, Space ticks the delete box;
// a controller's A starts, B leaves and X ticks the box, on the press, not the hold.
bool BuildWithWindow(std::vector<Target>& targets) {
    std::string title = Utf8(kGame.title);
    if (std::string blocker = Blocker(targets); !blocker.empty()) {
        MessageBox(title, blocker, true);
        return false;
    }
    Window w;
    if (!OpenWindow(w)) {
        // no display to ask on: build, saying how far it is, and start
        LOGR("Game code: no window (%s), building without one", SDL_GetError());
        return BuildSilently(targets);
    }
    SDL_DisableScreenSaver();  // no sleep while it works
    input::Init();
    std::atomic<int> result{-1};  // the build's, once it has ended
    std::thread worker([&] {
        bool ok = Build(targets);
        if (ok) g_progress.stage = Stage::Ready;
        result = ok;
    });
    bool open = true, announced = false;
    uint16_t held = 0;
    auto leave = [&](bool start) {
        g_start = start;
        open = false;
    };
    while (open) {
        bool ready = g_progress.stage == Stage::Ready;
        if (result == 0) break;  // failed or stopped; ready stays up for the player's pick
        if (ready && !announced) {
            announced = true;
            g_compiler_bytes = CompilerBytes();
            SDL_FlashWindow(w.window, SDL_FLASH_UNTIL_FOCUSED);
        }
        for (SDL_Event e; SDL_PollEvent(&e);) {
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                if (ready) leave(false);
                else if (!g_progress.cancel &&
                         MessageBox(title, "Stop preparing the game? What is done so far is kept, and the next start carries on.",
                                    false, true))
                    g_progress.cancel = true;
            } else if (e.type == SDL_EVENT_KEY_DOWN && ready) {
                if (e.key.key == SDLK_SPACE) g_delete_compiler = !g_delete_compiler;
                if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) leave(true);
                if (e.key.key == SDLK_ESCAPE) leave(false);
            } else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && ready && e.button.button == SDL_BUTTON_LEFT) {
                // the mouse is in window coordinates, the layout in the font's pixels
                int width = 0;
                SDL_GetWindowSize(w.window, &width, nullptr);
                float to_layout = width > 0 ? kWidth / float(width) : 1;
                float x = e.button.x * to_layout, y = e.button.y * to_layout;
                Layout l;
                if (Inside(l.start, x, y)) leave(true);
                else if (Inside(l.exit, x, y)) leave(false);
                else if (Inside(l.delete_toggle, x, y)) g_delete_compiler = !g_delete_compiler;
            }
        }
        uint16_t now = input::HeldOnAnyController();
        uint16_t pressed = now & ~held;
        held = now;
        if (ready && open) {
            if (pressed & 0x4000) g_delete_compiler = !g_delete_compiler;  // X
            if (pressed & 0x1000) leave(true);                             // A
            else if (pressed & 0x2000) leave(false);                       // B
        }
        Paint(w);
        SDL_Delay(50);
    }
    worker.join();
    bool ok = result == 1;
    if (ok && g_delete_compiler) DeleteCompiler();
    SDL_DestroyRenderer(w.renderer);
    SDL_DestroyWindow(w.window);
    SDL_EnableScreenSaver();
    // events of the closed window are not the game window's
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    if (!ok && !g_progress.cancel) MessageBox(title, FailureText(), true);
    return ok && g_start;
}

// one build at a time: a second copy of the game started meanwhile waits for it, then finds the library current
class BuildLock {
public:
    BuildLock() {
        std::error_code ec;
        fs::create_directories(BuildDir(), ec);
        fd_ = ::open((BuildDir() / ("." + Utf8(kGame.name) + "-GameCode.lock")).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ >= 0) ::flock(fd_, LOCK_EX);
    }
    ~BuildLock() {
        if (fd_ >= 0) ::close(fd_);
    }

private:
    int fd_ = -1;
};

}  // namespace

bool PrepareGameCodeQuiet(const GameFiles& game) {
    bool built = true;
    {
        BuildLock lock;
        std::vector<Image> images = Images();
        std::vector<Target> stale = StaleTargets(game, images);
        for (const Target& target : stale) LOGR("Game code: building %s.so", target.image->exe.c_str());
        if (stale.empty()) Say("progress 1 Already built");
        else built = BuildSilently(stale);
    }
    logx::Flush();
    return built;
}

bool PrepareGameCode(const GameFiles& game) {
    std::vector<Image> images = Images();
    {
        BuildLock lock;
        std::vector<Target> stale = StaleTargets(game, images);
        for (const Target& target : stale) LOGR("Game code: building %s.so", target.image->exe.c_str());
        if (!stale.empty() && !BuildWithWindow(stale)) return false;
    }
    for (const Image& image : images)
        if (image.xbe == IMAGE_XBE && dispatch::Load(CodeLibrary(image))) return true;
    MessageBox(Utf8(kGame.title), "The game's code could not be loaded, see the log in the logs folder.", true);
    return false;
}

}  // namespace app
