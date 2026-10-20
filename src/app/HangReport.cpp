// Отчёт о зависшем рабочем процессе (пишет watchdog): стеки всех потоков с именами функций
// (TahoeShell.pdb лежит рядом с exe; у системных DLL — имена экспортов) и мини-дамп для отладчика.

#include "common.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <dbghelp.h>
#include <tlhelp32.h>

#include <cstdio>

namespace tahoe {

namespace {

std::string hex(DWORD64 v) {
    char b[32];
    snprintf(b, sizeof(b), "0x%llx", (unsigned long long)v);
    return b;
}

std::string frameText(HANDLE process, DWORD64 addr) {
    std::string out;
    IMAGEHLP_MODULE64 mi{};
    mi.SizeOfStruct = sizeof(mi);
    const bool haveModule = SymGetModuleInfo64(process, addr, &mi) != FALSE;
    out = haveModule ? mi.ModuleName : "?";
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512];
    auto* si = reinterpret_cast<SYMBOL_INFO*>(buf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 511;
    DWORD64 disp = 0;
    if (SymFromAddr(process, addr, &disp, si)) {
        out += "!" + std::string(si->Name) + "+" + hex(disp);
    } else if (haveModule) {
        out += "+" + hex(addr - mi.BaseOfImage);
    } else {
        out += " " + hex(addr);
    }
    IMAGEHLP_LINE64 ln{};
    ln.SizeOfStruct = sizeof(ln);
    DWORD lineDisp = 0;
    if (SymGetLineFromAddr64(process, addr, &lineDisp, &ln) && ln.FileName) {
        const char* file = strrchr(ln.FileName, '\\');
        out += "  (" + std::string(file ? file + 1 : ln.FileName) + ":" + std::to_string(ln.LineNumber) + ")";
    }
    return out;
}

} // namespace

bool writeHangReport(HANDLE process, DWORD pid, const std::wstring& textPath, const std::wstring& dumpPath) {
    // Дамп — первым: MiniDumpWriteDump сам останавливает потоки на время записи
    if (HANDLE d = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        d != INVALID_HANDLE_VALUE) {
        MiniDumpWriteDump(process, pid, d,
                          (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                          nullptr, nullptr, nullptr);
        CloseHandle(d);
    }

    std::string out;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char head[128];
    snprintf(head, sizeof(head), "==== %04u-%02u-%02u %02u:%02u:%02u  pid %lu — не отвечает ====\r\n", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, pid);
    out += head;

    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
    const std::string symPath = narrow(exeDir());
    const bool sym = SymInitialize(process, symPath.c_str(), TRUE) != FALSE;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!t) continue;
        std::string name;
        PWSTR desc = nullptr;
        if (SUCCEEDED(GetThreadDescription(t, &desc)) && desc) {
            name = narrow(desc);
            LocalFree(desc);
        }
        out += "\r\n-- thread " + std::to_string(te.th32ThreadID) + (name.empty() ? "" : " \"" + name + "\"") + "\r\n";
        if (SuspendThread(t) != (DWORD)-1) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(t, &ctx)) {
                STACKFRAME64 f{};
                f.AddrPC.Offset = ctx.Rip;
                f.AddrPC.Mode = AddrModeFlat;
                f.AddrFrame.Offset = ctx.Rbp;
                f.AddrFrame.Mode = AddrModeFlat;
                f.AddrStack.Offset = ctx.Rsp;
                f.AddrStack.Mode = AddrModeFlat;
                for (int n = 0; n < 48; ++n) {
                    if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, t, &f, &ctx, nullptr, SymFunctionTableAccess64,
                                     SymGetModuleBase64, nullptr))
                        break;
                    if (!f.AddrPC.Offset) break;
                    out += "   " + (sym ? frameText(process, f.AddrPC.Offset) : hex(f.AddrPC.Offset)) + "\r\n";
                }
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
    if (sym) SymCleanup(process);

    if (HANDLE f = CreateFileW(textPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(f, out.data(), (DWORD)out.size(), &written, nullptr);
        CloseHandle(f);
        return true;
    }
    return false;
}

} // namespace tahoe
