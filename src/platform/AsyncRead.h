#pragma once
#include "common.h"
#include <winrt/Windows.Foundation.h>

namespace tahoe {
// Только для рабочего MTA. Completed назначается один раз. Делегат может прийти уже после
// отмены, поэтому он владеет событием и не обращается к сервису или его стеку.
template<class Op>
auto readAsync(const Op& op, const std::atomic<bool>& stop, DWORD budgetMs = 1500) {
    if (!op) throw winrt::hresult_error(E_POINTER);
    if (stop) {
        op.Cancel();
        throw winrt::hresult_error(E_ABORT);
    }
    auto done = std::make_shared<winrt::handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!*done) winrt::throw_last_error();
    op.Completed([done](auto const&, auto) noexcept { SetEvent(done->get()); });
    const auto start = GetTickCount64();
    while (!stop) {
        const auto elapsed = GetTickCount64() - start;
        const DWORD wait = elapsed >= budgetMs ? 0 : std::min<DWORD>(32, budgetMs - (DWORD)elapsed);
        const DWORD rc = WaitForSingleObject(done->get(), wait);
        if (rc == WAIT_OBJECT_0 && !stop) return op.GetResults();
        if (!wait || rc != WAIT_TIMEOUT) break;
    }
    try { op.Cancel(); } catch (...) {}
    throw winrt::hresult_error(stop ? E_ABORT : HRESULT_FROM_WIN32(ERROR_TIMEOUT));
}
} // namespace tahoe
