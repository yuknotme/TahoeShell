#pragma once
#include "common.h"

namespace tahoe {

// Пункт списка переходов программы: задача («Новое окно инкогнито»), ссылка её раздела («Часто посещаемые» у браузера)
// или недавний документ
struct JumpItem {
    std::wstring title;
    std::wstring path; // что запустить: программа (задача) или документ (недавние)
    std::wstring args;
    bool separator = false; // разделитель между задачами (программа может их ставить)
    bool elevated = false;  // ярлык «от имени администратора» (задача PowerShell «Run as Administrator»)
};

struct JumpCategory {
    std::wstring title; // название раздела — как его назвала программа
    std::vector<JumpItem> items;
};

struct JumpList {
    std::vector<JumpItem> tasks;            // задачи — без заголовка (у Mac — пункты программы в меню Dock)
    std::vector<JumpCategory> categories;   // свои разделы программы
    std::wstring recentAppId;               // есть недавние документы — чьи (читаются отдельно: recentItems, в фоне)
    bool empty() const { return tasks.empty() && categories.empty() && recentAppId.empty(); }
};

// Список переходов — то, что панель задач Windows показывает правым щелчком по значку программы: задачи и разделы
// (%APPDATA%\Microsoft\Windows\Recent\CustomDestinations), недавние документы (AutomaticDestinations). Файлы названы
// контрольной суммой идентификатора программы: [M] CRC64 (полином 0x92C64265D32139A4, отражённый, начало — все единицы)
// от AppUserModelID заглавными буквами в UTF-16; у программы без своего идентификатора Windows даёт ей путь exe с
// известной папкой вместо её пути — «{1AC14E77-…}\WindowsPowerShell\v1.0\powershell.exe». Проверено 29.10.2026 на файлах
// этого ПК: Chrome, Проводник, PowerShell, Терминал, Claude, Discord, Проигрыватель Windows. Поэтому идентификатор не
// вычисляется точно, а выбирается из кандидатов — тот, чей файл есть (совпадение 64-битной суммы случайно не бывает).
// Записи файла читает сам Windows (IPersistStream ярлыка): создаются только ярлык и элемент оболочки, другие классы из
// файла — нет
namespace jumplist {
// candidates — AppUserModelID программы (окна, ярлыка, Dock); exe — путь к ней. Задачи и разделы — сразу (файл маленький,
// разобранный хранится, пока файл не меняется); недавние — только чьи (recentAppId)
JumpList read(const std::vector<std::wstring>& candidates, const std::wstring& exe);
// Недавние документы (IApplicationDocumentLists): десятки миллисекунд — звать в фоновом потоке. done — в потоке, где
// вызвали (у него должна быть очередь сообщений)
void recentItems(const std::wstring& appId, unsigned count, std::function<void(std::vector<JumpItem>)> done);
// Запустить пункт: задачу — как записано; документ — программой opener, если задана (как панель задач: недавние файлы
// Блокнота++ открываются в нём, а не в программе по умолчанию)
void launch(const JumpItem& item, const std::wstring& opener = {});
std::wstring fileNameFor(const std::wstring& appId); // имя файла списка (сумма) — для проверок
// AppUserModelID из ярлыка (.lnk): программы на Electron и т. п. задают его только ярлыку; не ярлык или нет — пусто
std::wstring shortcutAppId(const std::wstring& path);
void shutdown();
} // namespace jumplist

} // namespace tahoe
