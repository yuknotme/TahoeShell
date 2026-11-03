#pragma once
#include "common.h"

namespace tahoe {

// Перевод строк текста со снимка — PostMessage(notify, WM_APP_TRANSLATED, tag, (LPARAM)new Translation)
struct Translation {
    std::vector<std::wstring> lines; // переводы строк в том же порядке (не вышло — пусто)
    std::wstring from, to;           // языки (ISO 639-1): определённый и куда переводили
    bool ok = false;
    std::wstring error;              // что не вышло — на языке интерфейса (строка баннера)
};

// «Перевести» в «Разметке» [≈ перевод Live Text у Mac]. У Windows своего переводчика нет: текст уходит в Google Translate
// (только по нажатию кнопки — так и написано рядом с ней). Переводит на язык интерфейса; текст уже на нём — на английский
// (английский интерфейс и английский текст — на русский). В своём потоке
void translateLines(std::vector<std::wstring> lines, HWND notify, WPARAM tag);
// То же синхронно (фоновый поток, проверка --text-check)
Translation translateLinesNow(const std::vector<std::wstring>& lines);

// Имя языка для подписи «Английский → Русский» (на языке интерфейса); незнакомый — сам код
std::wstring languageName(const std::wstring& code);

} // namespace tahoe
