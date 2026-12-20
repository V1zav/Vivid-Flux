#include "vivid_crash.h"

#if defined(_WIN32) && defined(VIVID_VERBOSE)

#include "vivid_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace vivid_crash {
namespace {

constexpr int MAX_REPORTS = 4;
constexpr int MAX_FRAMES = 48;

wchar_t g_fault_path[MAX_PATH] = {};
PVOID g_handle = nullptr;
std::atomic<int> g_reports{0};
std::atomic<bool> g_busy{false};

void out(HANDLE p_file, const char *p_fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, p_fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), p_fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    DWORD written = 0;
    WriteFile(p_file, buf, (DWORD)std::min(n, (int)sizeof(buf) - 1), &written, nullptr);
}

const char *code_name(DWORD p_code) {
    switch (p_code) {
        case EXCEPTION_ACCESS_VIOLATION: return "ACCESS_VIOLATION";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "ILLEGAL_INSTRUCTION";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "INT_DIVIDE_BY_ZERO";
        case EXCEPTION_IN_PAGE_ERROR: return "IN_PAGE_ERROR";
        default: return nullptr;
    }
}

void write_stack(HANDLE p_file, const CONTEXT *p_ctx) {
    HANDLE proc = GetCurrentProcess();
    HANDLE thread = GetCurrentThread();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
    SymInitialize(proc, nullptr, TRUE);

    CONTEXT ctx = *p_ctx;
    STACKFRAME64 frame = {};
    frame.AddrPC.Offset = ctx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;

    alignas(SYMBOL_INFO) char sym_buf[sizeof(SYMBOL_INFO) + 256];
    for (int i = 0; i < MAX_FRAMES; i++) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &frame, &ctx, nullptr,
                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
            break;
        }
        const DWORD64 pc = frame.AddrPC.Offset;
        if (pc == 0) break;

        char module[MAX_PATH] = "?";
        HMODULE hmod = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)pc, &hmod)) {
            char full[MAX_PATH];
            if (GetModuleFileNameA(hmod, full, MAX_PATH)) {
                const char *slash = std::strrchr(full, '\\');
                std::snprintf(module, sizeof(module), "%s", slash ? slash + 1 : full);
            }
        }

        SYMBOL_INFO *sym = reinterpret_cast<SYMBOL_INFO *>(sym_buf);
        std::memset(sym_buf, 0, sizeof(sym_buf));
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 disp = 0;
        const bool has_sym = SymFromAddr(proc, pc, &disp, sym) != FALSE;

        IMAGEHLP_LINE64 line = {};
        line.SizeOfStruct = sizeof(line);
        DWORD line_disp = 0;
        const bool has_line = SymGetLineFromAddr64(proc, pc, &line_disp, &line) != FALSE;

        const DWORD64 rva = hmod ? pc - (DWORD64)hmod : pc;
        if (has_line) {
            out(p_file, "  #%02d %s+0x%llx %s %s:%lu\r\n", i, module, (unsigned long long)rva,
                has_sym ? sym->Name : "?", line.FileName, line.LineNumber);
        } else {
            out(p_file, "  #%02d %s+0x%llx %s\r\n", i, module, (unsigned long long)rva,
                has_sym ? sym->Name : "?");
        }
    }
    SymCleanup(proc);
}

LONG CALLBACK handler(EXCEPTION_POINTERS *p_info) {
    const DWORD code = p_info->ExceptionRecord->ExceptionCode;
    const char *name = code_name(code);
    if (!name) return EXCEPTION_CONTINUE_SEARCH;
    if (g_reports.load() >= MAX_REPORTS) return EXCEPTION_CONTINUE_SEARCH;
    bool expected = false;
    if (!g_busy.compare_exchange_strong(expected, true)) return EXCEPTION_CONTINUE_SEARCH;
    g_reports.fetch_add(1);

    HANDLE f = CreateFileW(g_fault_path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        const EXCEPTION_RECORD *rec = p_info->ExceptionRecord;
        out(f, "==== first-chance %s (0x%08lx) at %p, thread %lu ====\r\n", name, code,
            rec->ExceptionAddress, GetCurrentThreadId());
        if (code == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
            const ULONG_PTR kind = rec->ExceptionInformation[0];
            out(f, "  %s of address 0x%llx\r\n", kind == 0 ? "READ" : (kind == 1 ? "WRITE" : "EXECUTE"),
                (unsigned long long)rec->ExceptionInformation[1]);
        }
        out(f, "  (if the process kept running, a later handler caught this)\r\n");
        write_stack(f, p_info->ContextRecord);

        // Log lines not yet flushed by the writer thread (non-blocking: skipped if the sink
        // mutex is held, e.g. the fault happened inside the logger itself).
        static char tail[64 * 1024];
        const size_t n = vivid_log::crash_copy_pending(tail, sizeof(tail));
        if (n > 0) {
            out(f, "  ---- unflushed log tail (%zu bytes) ----\r\n", n);
            DWORD written = 0;
            WriteFile(f, tail, (DWORD)n, &written, nullptr);
        }
        out(f, "\r\n");
        FlushFileBuffers(f);
        CloseHandle(f);
    }
    g_busy.store(false);
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void install(const std::string &p_log_dir_utf8) {
    if (g_handle) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::u8path(p_log_dir_utf8);
    const fs::path fault = dir / "fault.txt";
    const fs::path prev = dir / "fault.prev.txt";
    if (fs::exists(fault, ec)) {
        fs::remove(prev, ec);
        fs::rename(fault, prev, ec);
    }
    const std::wstring w = fault.wstring();
    if (w.size() >= MAX_PATH) return;
    std::memcpy(g_fault_path, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    g_handle = AddVectoredExceptionHandler(1, handler);
}

void uninstall() {
    if (g_handle) {
        RemoveVectoredExceptionHandler(g_handle);
        g_handle = nullptr;
    }
}

} // namespace vivid_crash

#else

namespace vivid_crash {
void install(const std::string &) {}
void uninstall() {}
} // namespace vivid_crash

#endif
