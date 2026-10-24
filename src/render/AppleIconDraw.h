#pragma once
#include "common.h"
#include "core/Config.h"
#include "platform/AppleIcons.h"

#include <d2d1_3.h>
#include <wincodec.h>

#include <unordered_map>

namespace tahoe {

// PNG с диска в растр D2D как есть, в родном размере (значки Apple из выгрузки), кэш по пути; неудача тоже запоминается
class PngCache {
public:
    ID2D1Bitmap* get(ID2D1DeviceContext* dc, IWICImagingFactory* wic, const std::wstring& path);
    void clear() { map_.clear(); }

private:
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> map_;
};

// Значок Apple по описанию (platform/AppleIcons: пакет Настроек, «app:…», «type:…»): видимый сквиркл — во весь
// прямоугольник r, как у Mac; есть картинка ровно такого холста — 1:1 на целых пикселях. false — значка в выгрузке нет
// (рисуйте свой)
bool drawAppleIcon(ID2D1DeviceContext* dc, PngCache& cache, IWICImagingFactory* wic, const std::wstring& spec, appleicons::Style style, RectF r,
                   float alpha);

// Настройки значков Apple из настроек TahoeShell: цвет «Однотонного» — цвет акцента (как у Mac; многоцветный — синий),
// значки из App Store — по переключателю. Вызывать после загрузки настроек
inline void applyAppleIconSettings(const Config& cfg) {
    for (const AccentSwatch& a : cfg.theme().accents)
        if (a.key == cfg.theme().accent) appleicons::setTint(a.color.r, a.color.g, a.color.b);
    appleicons::setAppStore(cfg.theme().appStoreIcons);
}

} // namespace tahoe
