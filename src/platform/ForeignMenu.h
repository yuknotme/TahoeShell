#pragma once
#include "common.h"
#include "platform/NativeMenus.h"

// Меню значка трея, нарисованное не Windows, а самой программой (Chromium/Electron: Discord, ChatGPT; CEF: Steam;
// WPF: EarTrumpet), — через UI Automation, как его читают программы экранного доступа. Пункты, серые пункты, галочки
// и подменю — из дерева доступности окна меню; выбор — Invoke (Toggle, Select) у самого пункта: программа получает
// ровно то, что от щелчка по нему. Всё — в своём потоке (многопоточный COM, как советует UI Automation): ответа чужого
// процесса ждём там, а не в потоке меню трея. [M] Прототип 29.10.2026 — в platform/NativeMenus.h
namespace tahoe::foreignmenu {

void post(std::function<void()> task); // в поток UI Automation
void stop();

// Одна попытка прочитать пункты открытого меню menu (и его подменю — раскрыв их на время чтения). false — пунктов нет:
// дерево ещё пустое (Chromium и CEF включают доступность по первому запросу, дерево появляется через десятки
// миллисекунд) или программа его не отдаёт (Telegram рисует меню сам и ничего о нём не сообщает).
// pids — процессы программы: подменю Chromium открывается своим окном
// settled — false: пункты есть, но меню ещё раскладывается (картинка пункта без размера — галочку Steam не узнать):
// стоит прочитать ещё раз, если есть время
bool read(HWND menu, const std::vector<DWORD>& pids, std::vector<NativeMenuItem>& items, bool* settled = nullptr);

// Выполнить пункт: путь — номера среди пунктов уровня (как их вернул read), titles — их названия (меню могло
// смениться — тогда пункт ищется по названию). false — пункта нет
bool invoke(HWND menu, const std::vector<DWORD>& pids, const std::vector<int>& path, const std::vector<std::wstring>& titles);

} // namespace tahoe::foreignmenu
