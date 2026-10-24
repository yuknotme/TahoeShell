#pragma once
#include "common.h"
#include "platform/MacIcons.h"

// Значки программ из Mac App Store — для программ этого ПК без значка Apple (ни с Mac пользователя, ни из архива с Mac —
// platform/MacIcons). Только если пользователь включил (theme.appStoreIcons; выключено по умолчанию: названия программ
// уходят в поиск App Store — itunes.apple.com). У найденной Mac-программы с тем же названием и издателем берётся картинка
// App Store — 1024 px в той же сетке, что значки Mac, — и раскладывается по размерам в выгрузку значков Apple
// (Default\apps\<программа> (App Store).app, index-extra.json с "source": "appstore"). Чего в App Store нет — запоминается
// (appstore-misses.json) и месяц не ищется снова. Всё — в фоновом потоке, не чаще запроса в 3 с.
namespace tahoe::appstore {

// Поиск в фоне (если ещё не идёт): программы Dock и «Пуска» без значка Apple. Новые значки — сообщение msg окну notify
void start(HWND notify, UINT msg);
// Остановить (выход, выключили в настройках): поток заканчивает текущий запрос и выходит
void stop();

// Найти программу в App Store и сохранить её значок в выгрузку dest; путь к папке значка или пусто (why — почему)
std::wstring fetch(const macicons::WantedApp& app, const std::wstring& dest, std::wstring* why);
// Подходит ли ответ поиска App Store (одна программа из "results") к программе Windows — для проверок
bool fits(const macicons::WantedApp& app, const Json& result);

} // namespace tahoe::appstore
