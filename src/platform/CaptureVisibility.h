#pragma once
#include "common.h"

namespace tahoe::capture {

// Видны ли окна TahoeShell на скриншотах, записи и демонстрации экрана.
// Видны (по умолчанию) — фон для стекла берётся из обоев (Backdrop::startWallpaper), иначе захват экрана
// видел бы и сами панели. Скрыты — фон живой (захват экрана), но скриншоты показывают пустой рабочий стол.
void setVisible(bool visible);
bool visible();
// Зарегистрировать наше окно: ему сразу ставится нужная видимость, и она меняется вместе с настройкой
void protect(HWND hwnd);

} // namespace tahoe::capture
