#include "log.h"

#include <windows.h>

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>

namespace {

// All of a line in one piece, and with nothing that a crash may have left locked.
void Line(const char *s) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[1024];
    const int n = std::snprintf(b, sizeof(b) - 1, "%02d:%02d:%02d.%03d [bridge] %s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, s);
    const DWORD size = static_cast<DWORD>(std::clamp<int>(n, 0, sizeof(b) - 2));
    b[size] = '\n';
    DWORD wrote;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), b, size + 1, &wrote, nullptr);
}

LONG WINAPI Crashed(EXCEPTION_POINTERS *e) {
    const void *at = e->ExceptionRecord->ExceptionAddress;
    HMODULE in = nullptr;
    char name[MAX_PATH] = "?";
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(at), &in);
    GetModuleFileNameA(in, name, sizeof(name) - 1);
    const char *last = name;   // (without its folder, which may name the person)
    for (const char *p = name; *p; p++)
        if (*p == '\\')
            last = p + 1;
    char b[512];
    std::snprintf(b, sizeof(b), "CRASHED: exception 0x%08lx at %s+0x%llx", e->ExceptionRecord->ExceptionCode, last,
                  static_cast<unsigned long long>(static_cast<const char *>(at) - reinterpret_cast<const char *>(in)));
    Line(b);
    return EXCEPTION_CONTINUE_SEARCH;   // (Windows keeps its own report)
}

// Where an exception leaves a thread: the filter above does not see that.
void Aborted(int) {
    char b[512] = "CRASHED: given up by the program itself";
    try {
        if (const std::exception_ptr e = std::current_exception())
            std::rethrow_exception(e);
    } catch (const std::exception &e) {
        std::snprintf(b, sizeof(b), "CRASHED: nobody caught: %s", e.what());
    } catch (...) {
    }
    Line(b);
}

} // namespace

void Log(const std::string &s) { Line(s.c_str()); }

void LogCrashes() {
    SetUnhandledExceptionFilter(Crashed);
    std::signal(SIGABRT, Aborted);
    _set_abort_behavior(0, _WRITE_ABORT_MSG);
}

std::string Span(long long ns) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.1f s", static_cast<double>(std::max(ns, 0ll)) / 1e9);
    return b;
}
