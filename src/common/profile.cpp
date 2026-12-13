// A sampling profiler for finding what a slow frame spends its time in. RIDDICK_PROFILE set: every 2 ms each thread's
// instruction pointer is read, and every 5 s the busiest places are logged, as the recompiled function (sub_...) or
// the host function the pointer was in.
// Windows only: on Linux the switch does nothing.
#ifndef _WIN32
void RiddickProfileInit() {}
#else
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "kernel/kernel.h"

#pragma comment(lib, "dbghelp.lib")

namespace dispatch {
uint32_t GuestFunctionAt(const void* host);
}

namespace {

std::string HostName(DWORD64 ip) {
    char buf[sizeof(SYMBOL_INFO) + 256] = {};
    SYMBOL_INFO* si = reinterpret_cast<SYMBOL_INFO*>(buf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 255;
    DWORD64 off = 0;
    if (SymFromAddr(GetCurrentProcess(), ip, &off, si)) return si->Name;
    HMODULE m = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(ip), &m))
        GetModuleFileNameA(m, path, MAX_PATH);
    const char* base = std::strrchr(path, 92);  // backslash
    return base ? base + 1 : path;
}

// every thread's call stack, when a file named dump_stacks appears beside the exe: for finding what a hang waits on
void DumpStacks(std::map<DWORD, HANDLE>& threads) {
    for (auto& [id, h] : threads) {
        if (!h || SuspendThread(h) == DWORD(-1)) continue;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        std::string line;
        if (GetThreadContext(h, &c)) {
            STACKFRAME64 f{};
            f.AddrPC.Offset = c.Rip;
            f.AddrFrame.Offset = c.Rbp;
            f.AddrStack.Offset = c.Rsp;
            f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
            for (int i = 0; i < 28 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), h, &f, &c, nullptr,
                                                  SymFunctionTableAccess64, SymGetModuleBase64, nullptr); i++) {
                if (!f.AddrPC.Offset) break;
                uint32_t fn = dispatch::GuestFunctionAt(reinterpret_cast<const void*>(f.AddrPC.Offset));
                char b[32];
                std::snprintf(b, sizeof b, "sub_%08X", fn);
                line += " < " + (fn ? std::string(b) : HostName(f.AddrPC.Offset));
            }
        }
        ResumeThread(h);
        LOGR("stack: thread %lu%s", id, line.c_str());
    }
    auto r = [](uint32_t va) { return *static_cast<const uint32_t*>(kernel::HostPtr(va)); };
    LOGR("chain: free %08X..%08X own %08X..%08X shown %08X queue %08X..%08X blanks %u of %u, vsync %u pending %u, last made %08X %08X",
         r(0x55C450), r(0x55C454), r(0x55C458), r(0x55C45C), r(0x55C464), r(0x557A58), r(0x557A5C), r(0x557A54),
         r(0x53BFE4), r(0x53BFE0), r(0x53BFDC), r(0x55C468), r(0x55C46C));
    logx::Flush();
}

void Run() {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    std::map<std::pair<DWORD, DWORD64>, uint32_t> hits;  // thread, guest function or host ip
    std::map<DWORD, uint32_t> waits;
    std::map<DWORD, HANDLE> threads;
    uint32_t rounds = 0;
    std::vector<DWORD> watch;
    ULONGLONG last = GetTickCount64();
    for (;;) {
        Sleep(2);
        if (rounds % 500 == 0) {
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
                if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
                if (!threads.count(te.th32ThreadID))
                    threads[te.th32ThreadID] = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            }
            CloseHandle(snap);
        }
        // every thread for the first rounds of a report, then only the four that were busiest in those: suspending
        // sixty threads every 2 ms slowed the game it was measuring
        if (rounds == 25) {
            std::map<DWORD, uint32_t> busy;
            for (auto& [k, n] : hits) {
                bool guest = k.second < 0x100000000ull;
                std::string name = guest ? "" : HostName(k.second);
                if (guest || (name.find("Wait") == std::string::npos && name.find("Delay") == std::string::npos &&
                              name.find("GetMessage") == std::string::npos))
                    busy[k.first] += n;
            }
            std::vector<std::pair<uint32_t, DWORD>> order;
            for (auto& [id, n] : busy) order.push_back({n, id});
            std::sort(order.rbegin(), order.rend());
            watch.clear();
            for (size_t i = 0; i < order.size() && i < 4; i++) watch.push_back(order[i].second);
            hits.clear();
        }
        if (rounds % 250 == 0 && GetFileAttributesA("dump_stacks") != INVALID_FILE_ATTRIBUTES) {
            DeleteFileA("dump_stacks");
            DumpStacks(threads);
        }
        rounds++;
        for (auto& [id, h] : threads) {
            if (rounds > 25 && std::find(watch.begin(), watch.end(), id) == watch.end()) continue;
            if (!h || SuspendThread(h) == DWORD(-1)) continue;
            CONTEXT c{};
            c.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(h, &c)) {
                uint32_t fn = dispatch::GuestFunctionAt(reinterpret_cast<const void*>(c.Rip));
                hits[{id, fn ? DWORD64(fn) : c.Rip}]++;
            }
            ResumeThread(h);
        }
        if (GetTickCount64() - last < 5000) continue;
        last = GetTickCount64();
        // host places by name, so one function's many instructions count together
        std::map<std::pair<DWORD, std::string>, uint32_t> named;
        for (auto& [k, n] : hits) {
            char b[32];
            std::snprintf(b, sizeof b, "sub_%08X", uint32_t(k.second));
            named[{k.first, k.second < 0x100000000ull ? std::string(b) : HostName(k.second)}] += n;
        }
        std::vector<std::pair<uint32_t, std::pair<DWORD, std::string>>> top;
        for (auto& [k, n] : named) top.push_back({n, k});
        std::sort(top.rbegin(), top.rend());
        rounds = rounds > 25 ? rounds - 25 : 1;
        LOGR("profile: %u rounds", rounds);
        for (size_t i = 0; i < top.size() && i < 45; i++)
            LOGR("profile: %5.1f%% thread %lu %s", top[i].first * 100.0 / rounds, top[i].second.first, top[i].second.second.c_str());
        logx::Flush();
        hits.clear();
        rounds = 0;
    }
}

}  // namespace

void RiddickProfileInit() {
    if (const char* v = std::getenv("RIDDICK_PROFILE"); v && *v) std::thread(Run).detach();
}
#endif
