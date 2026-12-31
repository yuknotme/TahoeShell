#pragma once
#include "common.h"
#include <deque>
#include <optional>

namespace tahoe::finder {
inline constexpr ULONG_PTR kCopyCommand=0x504F4654; // TFOP
inline constexpr DWORD kExitElevated=6, kExitCloseApp=7;
inline constexpr size_t kWindows=10;

struct Names {
    std::wstring instance, mutex, ready, appClass, windowClass, shadowClass, appId;
    std::wstring stateFile, windowFile, log, launchLog;
};
Names namesFor(const std::wstring& instance);
bool validInstance(const std::wstring& instance);
HWND findWindowOfClass(const std::wstring& cls);
int quitFinder(const std::wstring& instance,DWORD timeoutMs);

// These are always folders. Do not pass command lines, shell verbs, devices
// or URLs to Windows. Network paths require an explicit user navigation.
bool validAddress(const std::wstring& path);
std::wstring quotePath(std::wstring_view path);
std::wstring arguments(const std::wstring& folder={});
void launchBrowser(const std::wstring& folder={});
bool isBrowserWindow(HWND h);

struct Requests {
    struct Request {std::wstring path; bool separate=false;};
    static constexpr size_t limit=16;
    std::deque<Request> queue;
    bool accept(const COPYDATASTRUCT& data,HWND destination);
    bool put(Request request,HWND destination);
    std::optional<Request> pop();
};
} // namespace tahoe::finder
