#pragma once

namespace tahoe {
// Local cleanup for C APIs and WinRT events, including early returns.
// Keep it scoped to the statement that creates the resource.
template<class F> struct OnExit final {
    F action;
    explicit OnExit(F fn) : action(fn) {}
    OnExit(const OnExit&) = delete;
    OnExit& operator=(const OnExit&) = delete;
    ~OnExit() noexcept { try { action(); } catch (...) {} }
};
} // namespace tahoe
