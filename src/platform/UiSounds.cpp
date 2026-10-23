#include "platform/UiSounds.h"

#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

#pragma comment(lib, "winmm.lib")

namespace tahoe::uisound {

namespace {

std::atomic<bool> g_ui{true}, g_volume{false};

// WAV в памяти: 16 бит, моно
std::vector<uint8_t> makeWav(const std::vector<int16_t>& samples, uint32_t rate) {
    const uint32_t data = (uint32_t)samples.size() * 2;
    std::vector<uint8_t> w(44 + data);
    auto put32 = [&](size_t at, uint32_t v) { memcpy(&w[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { memcpy(&w[at], &v, 2); };
    memcpy(&w[0], "RIFF", 4);
    put32(4, 36 + data);
    memcpy(&w[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1); // PCM
    put16(22, 1); // моно
    put32(24, rate);
    put32(28, rate * 2);
    put16(32, 2);
    put16(34, 16);
    memcpy(&w[36], "data", 4);
    put32(40, data);
    memcpy(&w[44], samples.data(), data);
    return w;
}

// «Выдох»: шум с быстрой атакой и затуханием, без низа и верха — мягкий хлопок, как дымок в Dock Mac (сам звук Apple
// не используем). Параметры звука — свойство самого звука, не интерфейса
const std::vector<uint8_t>& poofWav() {
    static const std::vector<uint8_t> wav = [] {
        const uint32_t rate = 22050;
        const float seconds = 0.32f, attack = 0.012f, decay = 0.075f, level = 0.32f;
        const size_t n = (size_t)(rate * seconds);
        std::vector<int16_t> s(n);
        uint32_t seed = 0x2545F491u;
        float lp = 0, lp2 = 0, hp = 0, prev = 0;
        const float aLp = 1.0f - std::exp(-2.0f * 3.14159265f * 1800.0f / rate); // ~1.8 кГц, дважды
        const float aHp = std::exp(-2.0f * 3.14159265f * 180.0f / rate);         // срез ниже ~180 Гц
        for (size_t i = 0; i < n; ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            const float noise = (float)(seed & 0xFFFF) / 32768.0f - 1.0f;
            lp += aLp * (noise - lp);
            lp2 += aLp * (lp - lp2);
            hp = aHp * (hp + lp2 - prev);
            prev = lp2;
            const float t = (float)i / rate;
            const float env = (t < attack ? t / attack : std::exp(-(t - attack) / decay));
            const float v = std::clamp(hp * env * level * 4.0f, -1.0f, 1.0f);
            s[i] = (int16_t)(v * 32767.0f);
        }
        return makeWav(s, rate);
    }();
    return wav;
}

} // namespace

void setEnabled(bool uiSounds, bool volumeFeedback) {
    g_ui = uiSounds;
    g_volume = volumeFeedback;
}

bool uiSoundsEnabled() { return g_ui; }

void poof() {
    if (!g_ui) return;
    PlaySoundW(reinterpret_cast<LPCWSTR>(poofWav().data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void trash() {
    if (!g_ui) return;
    wchar_t path[MAX_PATH] = {};
    if (!ExpandEnvironmentStringsW(L"%SystemRoot%\\Media\\Windows Recycle.wav", path, MAX_PATH)) return;
    PlaySoundW(path, nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
}

void volumeFeedback() {
    if (!g_volume) return;
    PlaySoundW(L"SystemDefault", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
}

} // namespace tahoe::uisound
