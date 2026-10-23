#pragma once
#include "common.h"

// Устройства звука (Core Audio) для страниц «Звук» и «Клавиатура → Диктовка»: список активных и смена устройства по
// умолчанию (IPolicyConfig — как «Параметры Windows»). Реализация — в PanesMedia.cpp
namespace tahoe::prefs {

struct AudioEndpoint {
    std::wstring id, name, type;
    bool isDefault = false;
};

std::vector<AudioEndpoint> audioEndpoints(bool capture);
void setDefaultAudioEndpoint(const std::wstring& id);

} // namespace tahoe::prefs
