#include "core/Log.h"

#include <cstdarg>
#include <cstdio>

namespace tahoe {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;
}

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string narrow(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring toLower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

void logInit(const std::wstring& path) {
    std::lock_guard lock(g_logMutex);
    if (g_logFile) fclose(g_logFile);
    g_logFile = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
}

void logLine(const char* fmt, ...) {
    char buf[2048];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int n = snprintf(buf, sizeof(buf), "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf + n, sizeof(buf) - n - 2, fmt, args);
    va_end(args);
    strcat_s(buf, "\n");
    OutputDebugStringA(buf);
    std::lock_guard lock(g_logMutex);
    if (g_logFile) {
        fputs(buf, g_logFile);
        fflush(g_logFile);
    }
}

} // namespace tahoe
