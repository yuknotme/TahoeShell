#pragma once
#include "common.h"

#include <vector>

// Состояние окон Finder на диске (finder-state.json, docs/architecture.md → «Finder»): что открыто сейчас — то и
// откроется при следующем запуске (после падения, после --finder-quit при обновлении, после выхода из системы — как
// «Открывать окна при повторном входе» Mac). Пользователь сам закрыл все окна — восстанавливать нечего.
//
// Защита от падений по кругу (чужое расширение оболочки роняет процесс на одной папке): clean — прошлый процесс
// закончил штатно; нет — у каждой папки окна, открытого в нём недавно (не settled), счёт «ненормальных завершений
// подряд» (strikes) +1, у остальных — сброс. Папку со счётом finder.crashStrikes и больше (motion.json, 2) не
// восстанавливаем — строка в журнал.
namespace tahoe::finder {

struct SavedWindow {
    std::wstring folder;
    RECT rect{};       // px того монитора, где было окно
    float scale = 1;   // pt → px окна в тот момент (монитор с другим масштабом — тот же размер в pt)
    // Окно показало эту папку и проработало с ней finder.crashSettleMs: ненормальный конец процесса после этого — не её
    // вина (выключили питание, «Снять задачу»), счёт падений ей не растёт. Нет — окно открыли или перешли недавно
    bool settled = false;
};

struct SessionState {
    std::vector<SavedWindow> windows;                 // верхнее окно первым
    bool clean = true;                                // процесс, писавший файл, закончил штатно
    std::vector<std::pair<std::wstring, int>> strikes; // папка → сколько ненормальных завершений подряд она была открыта
};

// Нет файла или он не разобрался — пустое состояние (clean, без окон)
SessionState readSession(const std::wstring& path);
// Атомарно: временный файл + замена (core/Config.h → writeFileUtf8)
bool writeSession(const std::wstring& path, const SessionState& s);

} // namespace tahoe::finder
