#pragma once
#include "platform/TextRecognizer.h"

namespace tahoe {

// «Скрыть личное» в «Разметке» и при копировании снимка: что размыть по распознанному тексту.
// Basic — почты, телефоны, номера карт и счетов; Strict — ещё имена и фамилии, адреса, коды, пароли и ключи
// (слово после «код», «пароль», «PIN»…, длинные строки из букв и цифр), QR-коды; All — весь текст
enum class PrivacyLevel { Off, Basic, Strict, All };

// Рамки (точки картинки) того, что скрыть: по словам, соседние слова одной находки — одной рамкой, с небольшим полем
std::vector<RectF> privacyRects(const TextScan& scan, PrivacyLevel level);

} // namespace tahoe
