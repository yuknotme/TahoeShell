#pragma once
#include "common.h"

namespace tahoe {

enum class ArgusState { Off, Ok, Missing, Unavailable, NoSensor, Stale };
struct ArgusReading {
    ArgusState state = ArgusState::Off;
    float celsius = -1;
    ULONGLONG expires = 0;
};

// Только поток SystemStats. Один дочерний stdio-клиент на время показа «Системы».
// Читаем get_overview у работающего Argus. Настройки доступа Argus не меняем.
class ArgusTemperature {
public:
    ArgusTemperature();
    ~ArgusTemperature();
    ArgusTemperature(const ArgusTemperature&) = delete;
    ArgusTemperature& operator=(const ArgusTemperature&) = delete;

    ArgusReading read(const std::function<bool()>& cancelled);
    void disconnect();

private:
    struct Session;
    std::unique_ptr<Session> session_;
    ULONGLONG retryAt_ = 0;
    ArgusState failure_ = ArgusState::Unavailable;
};
} // namespace tahoe
