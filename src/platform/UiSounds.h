#pragma once
#include "common.h"

// Звуки интерфейса, как у Mac («Звук» → «Звуковые эффекты»):
//   «Звуковые эффекты интерфейса» — хлопок, когда значок убран из Dock, и звук очищенной Корзины;
//   «Подавать звуковой сигнал при изменении громкости» — сигнал, когда громкость меняют ползунком, колесом или клавишами.
// Включённость задаёт оболочка по конфигу (theme.uiSounds, theme.volumeFeedback); звук — асинхронно, интерфейс не ждёт.
namespace tahoe::uisound {

void setEnabled(bool uiSounds, bool volumeFeedback);
bool uiSoundsEnabled();

void poof();            // значок убран из Dock (своё: короткий «выдох» шума — звуки Apple не берём)
void trash();           // Корзина очищена — звук Корзины Windows (Media\Windows Recycle.wav)
void volumeFeedback();  // громкость изменена — «Стандартный звук» Windows (как у прежнего регулятора громкости Windows)

} // namespace tahoe::uisound
