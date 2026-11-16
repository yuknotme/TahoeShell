#pragma once
#include "common.h"

#include <condition_variable>
#include <mutex>
#include <thread>

namespace tahoe {

// Показания «Системы» (Пункт управления, строка меню): загрузка и температура процессора и видеокарты, память.
// Значение < 0 — неизвестно (нет датчика или ещё не измерено)
struct SystemStatsSample {
    float cpuLoad = -1, cpuTemp = -1;  // 0…1, °C
    bool cpuTempNoAccess = false;      // программа-датчик работает, но температуру процессора не отдаёт (не от администратора)
    float gpuLoad = -1, gpuTemp = -1;
    double memUsed = 0, memTotal = 0;  // байты
    std::wstring cpuName, gpuName;
};

// Опрос — в своём потоке и только пока показания где-то видны (setActive): у датчиков нет событий, поэтому раз в
// interval секунд. Готовые показания → WM_APP_STATS окну notify.
// Откуда: загрузка процессора — GetSystemTimes; видеокарты — счётчики PDH «GPU Engine» (как в Диспетчере задач,
// самый занятый движок этой видеокарты); температура видеокарты — D3DKMT (ADAPTERPERFDATA, тоже как в Диспетчере задач, любой
// производитель); память — GlobalMemoryStatusEx. [M] 27.10.2026 температуру процессора Windows без своего драйвера не
// отдаёт (термозона ACPI на ПК пользователя — заглушка 27,8 °C), поэтому — у программы-датчика, если она запущена: HWiNFO
// (общая память, «Shared Memory Support»), LibreHardwareMonitor / OpenHardwareMonitor (их WMI), Core Temp (общая память);
// датчик «CPU Package» / «Tctl/Tdie» — весь процессор, не одно ядро. Без программы температуры процессора нет. [M] 16.11.2026
// Argus (диспетчер задач) и драйвер PawnIO температуру другим программам не отдают
class SystemStats {
public:
    void start(HWND notify);
    void stop();
    void setActive(bool active);
    void setInterval(float seconds);
    SystemStatsSample sample() const;

private:
    void worker();
    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool active_ = false, quit_ = false;
    float interval_ = 2;
    SystemStatsSample sample_;
};

} // namespace tahoe
