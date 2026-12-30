#pragma once
#include "common.h"

struct IMFSensorActivitiesReport;

namespace tahoe {

// Только признак потока. Источник камеры не создаётся, доступ к её кадрам не нужен.
struct CameraUse {
    bool anonymous = false; // монитор сообщил о потоке без PID
    std::vector<DWORD> pids;
    bool active() const { return anonymous || !pids.empty(); }
    bool operator==(const CameraUse&) const = default;
};

// Неполный отчёт без активных потоков не должен погасить индикатор.
bool readCameraUse(IMFSensorActivitiesReport* report, CameraUse& use);

class CameraActivity {
public:
    CameraActivity();
    ~CameraActivity();
    CameraActivity(const CameraActivity&) = delete;
    CameraActivity& operator=(const CameraActivity&) = delete;
    HRESULT start();
    HANDLE event() const;
    CameraUse current() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tahoe
