#pragma once
#include "render/Device.h"

namespace tahoe {

// Сохраняет PNG «как видит пользователь»: наш кадр (премультиплицированный) поверх захваченного фона.
// Нужен потому, что окна TahoeShell исключены из обычных скриншотов (WDA_EXCLUDEFROMCAPTURE).
bool saveCompositePng(Device& dev, ID3D11Texture2D* foreground, ID3D11Texture2D* background, const std::wstring& path);

} // namespace tahoe
