#pragma once
#include <memory>
#include <mutex>
namespace tahoe {
// Короткий сигнал из чужого потока может уже находиться в пути, когда снята
// подписка WinRT. При stop() ждём только текущий сигнал и отзываем адрес.
// Внутри signal допустимы только флаги и пробуждение, без ожиданий и вызовов COM.
template<class T> class CallbackTarget {
    struct State {
        std::mutex mutex;
        T* owner = nullptr;
    };
    std::shared_ptr<State> state_;
public:
    CallbackTarget() = default;
    explicit CallbackTarget(T* owner) : state_(std::make_shared<State>()) { state_->owner=owner; }
    void disconnect() const {
        if (!state_) return;
        std::lock_guard lock(state_->mutex);
        state_->owner=nullptr;
    }
    template<class F> void signal(F fn) const noexcept {
        if (!state_) return;
        try {
            std::lock_guard lock(state_->mutex);
            if (state_->owner) fn(*state_->owner);
        } catch (...) {}
    }
};
} // namespace tahoe
