#pragma once
#include "platform/QrDecoder.h"

namespace tahoe {

// Слово и строка распознанного текста; рамки — в точках картинки
struct TextWord {
    std::wstring text;
    RectF box;
};
struct TextLine {
    std::wstring text;
    RectF box;
    std::vector<TextWord> words;
};

// Что нашлось на картинке: строки текста (сверху вниз, как их отдала Windows) и QR-коды
struct TextScan {
    std::vector<TextLine> lines;
    std::vector<QrCode> codes;
    std::wstring language;       // каким языком читали (тег BCP-47 основного движка); пусто — распознавания нет
    bool ok = false;             // распознавание было (пустой текст при ok — текста на картинке нет)
    std::wstring all() const;    // весь текст: строки через перевод строки, потом тексты QR-кодов
    bool empty() const { return lines.empty() && codes.empty(); }
};

// «Скопировать текст» (Live Text у Mac) — Windows.Media.Ocr, без сторонних библиотек. Мелкий текст экрана Windows читает
// плохо — картинка сначала увеличивается (theme.island.ocrScale); русский движок читает и латиницу, а слова без кириллицы
// берутся у английского (он точнее в регистре и похожих буквах). Нет русского — язык профиля пользователя.
// Синхронно (поток с MTA или любой фоновый — не поток окон)
TextScan recognizeTextNow(const uint8_t* bgra, UINT width, UINT height, float upscale);
// В своём потоке; готово — PostMessage(notify, WM_APP_TEXT_FOUND, tag, (LPARAM)new TextScan)
void recognizeText(std::vector<uint8_t> bgra, UINT width, UINT height, float upscale, HWND notify, WPARAM tag);
// Есть ли распознавание текста в Windows (хоть один язык)
bool textRecognitionAvailable();

} // namespace tahoe
