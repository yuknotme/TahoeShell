#pragma once
#include "common.h"

namespace tahoe {

// Значки «Острова»: символы SF из SF Pro (как во всей оболочке, design().drawSymbol); нет шрифта — свои линии того же вида
// (скруглённые концы и стыки). size — сторона квадрата значка, px
enum class IslandIcon {
    Play, Pause, Backward, Forward, Note, Bell, Tray, Timer, Stopwatch,
    Speaker, SpeakerMute, Sun, Globe, CapsLock, Battery, Bolt, Download, Camera, Mic, Video,
    Close, Plus, Folder, Copy, Zip, Trash, Open, Check, Doc, Gear, Stop,
    ShotArea, ShotWindow, ShotScreen, More, // «Снимок экрана»: область, окно, весь экран, «Параметры»
    RecordScreen, RecordArea, TextScan,      // запись экрана и области, «Скопировать текст»
    Inbox, BellLine,                         // переключатель страниц: полка (лоток) и уведомления — контуром
    ChevronLeft, ChevronRight,               // «‹ ›» у края полки, когда ряд длиннее её
    AirPlay,                                 // вывод звука (плеер): меню «Звук» с устройствами
    ArrowUp                                  // «отправить» у поля ответа под уведомлением
};

// Символ SF, которым рисуется значок (nullptr — свои линии); кегль символа — size × kIslandSymbolScale, толщина — «средняя»
// (weight > 1.05 — полужирная), по горизонтали — по ширине глифа
const char* islandSymbol(IslandIcon icon, float level = 1.0f);
constexpr float kIslandSymbolScale = 0.86f;

// level — для Speaker (0..1, сколько дуг), Battery (заряд); weight — множитель толщины линий
void drawIslandIcon(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, IslandIcon icon, D2D1_POINT_2F center, float size,
                    ID2D1Brush* brush, float level = 1.0f, float weight = 1.0f);

} // namespace tahoe
