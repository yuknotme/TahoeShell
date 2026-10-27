#pragma once
#include "common.h"

namespace tahoe::setup {

// Ассистент первого запуска — свой процесс того же exe (как «Системные настройки»):
//   TahoeShell.exe --app setup [--config …] [--shaders …]
//   снимок шага: … --snapshot out.png [--pane hello|language|appearance|dock|extras|install|done] [--appearance light|dark]
//                [--lang ru|en] [--backdrop обои.png] --exit-after (окно с тенью поверх обоев — своих или этих)
//   самопроверка: … --self-test <папка> (снимки всех шагов в обоих оформлениях; систему и user.json не трогает)
struct Options {
    std::wstring configDir, shaderDir;
    std::wstring snapshot;
    std::wstring page;
    std::wstring selfTest;
    std::wstring appearance, lang, accent, backdrop;
    bool exitAfter = false;
};

// Код выхода: 0 — пройден (можно запускать оболочку), 1 — закрыт, не дойдя до конца, 2 — уже открыт другой
int run(const Options& opts);
// Сторож при первом запуске: открыть ассистент отдельным процессом и дождаться. true — запускать оболочку
bool runAndWait(const std::wstring& configDir, const std::wstring& shaderDir);

} // namespace tahoe::setup
