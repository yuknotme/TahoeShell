#include "setup/SetupInstall.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/AppleIcons.h"
#include "platform/Autostart.h"
#include "render/Draw2D.h"
#include "settings/WinSettings.h"

namespace tahoe::setup {

std::wstring doneMarkerPath() { return appDataDir() + L"\\setup-done"; }

bool needed() { return !fileExists(Config::userPath()) && !fileExists(doneMarkerPath()); }

void applyChoices(const Choices& ch, const Config& cfg, Json& user) {
    if (!user.isObject()) user = Json::object();
    user.setPath("theme.language", Json(ch.lang));
    user.setPath("theme.appearance", Json(ch.appearance));
    user.setPath("theme.accent", Json(ch.accent));
    user.setPath("theme.dock.position", Json(ch.dockEdge));
    user.setPath("theme.dock.iconStyle", Json(ch.iconStyle));
    const auto& d = cfg.theme().dock;
    const float size = std::round(std::clamp(ch.dockSize, d.minIconSize, d.maxIconSize));
    user.setPath("theme.dock.iconSize", Json((double)size));
    user.setPath("theme.dock.magnification", Json(ch.magnify));
    // Увеличение — вдвое (как 40 → 80 по умолчанию), не меньше стандартного и не больше 128, как у ползунка Mac
    if (ch.magnify) user.setPath("theme.dock.magnifiedSize", Json((double)std::clamp(std::round(size * 2), d.magnifiedSize, 128.0f)));
    user.setPath("theme.appStoreIcons", Json(ch.appStore));
    user.setPath("theme.uiSounds", Json(ch.sounds));
}

bool fontsAvailable(IDWriteFactory* dw) {
    IDWriteFontCollection* fonts = appFontCollection(dw);
    UINT32 index = 0;
    BOOL exists = FALSE;
    return fonts && SUCCEEDED(fonts->FindFamilyName(L"SF Pro", &index, &exists)) && exists;
}

bool iconsAvailable() { return appleicons::available(); }

Installer::~Installer() {
    if (thread_.joinable()) thread_.join();
}

InstallState Installer::state() const {
    std::lock_guard<std::mutex> l(mutex_);
    return state_;
}

void Installer::step(HWND notify, const std::function<void(InstallState&)>& change) {
    {
        std::lock_guard<std::mutex> l(mutex_);
        change(state_);
    }
    if (notify) PostMessageW(notify, WM_APP_SETUP, 0, 0);
}

void Installer::start(const Choices& ch, const Config& cfg, const InstallTargets& t, const InstallState& found, HWND notify) {
    if (thread_.joinable()) return; // уже идёт (дважды «Продолжить»)
    state_ = found;
    state_.done = 0;
    state_.finished = false;
    state_.settingsOk = state_.autostartOk = true;
    // Настройки собираются здесь, в потоке окон (Config читается только им); пишутся — в фоне
    bool ok = false;
    Json user = Json::parse(readFileUtf8(t.userJson, &ok));
    if (!ok || !user.isObject()) user = Json::object();
    applyChoices(ch, cfg, user);
    const std::string userText = user.dump(2);
    thread_ = std::thread([this, ch, t, userText, notify] {
        // Шрифты и значки — уже в папке программы: шаг только отмечается (окно показывает их по одному)
        step(notify, [](InstallState& s) { s.done = 1; });
        step(notify, [](InstallState& s) { s.done = 2; });
        // Настройки: user.json, тема Windows (TahoeShell всегда в теме Windows — «Светлое» и «Тёмное» меняют её саму,
        // как в Системных настройках) и журнал буфера обмена для Spotlight
        const bool written = writeFileUtf8(t.userJson, userText);
        if (t.system) {
            if (ch.appearance == "light") win::setWindowsDark(false);
            if (ch.appearance == "dark") win::setWindowsDark(true);
            if (ch.clipboard) win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Clipboard", L"EnableClipboardHistory", 1);
        }
        TLOG("setup: settings %s (%s)", written ? "written" : "NOT written", narrow(t.userJson).c_str());
        step(notify, [written](InstallState& s) {
            s.done = 3;
            s.settingsOk = written;
        });
        // Запуск при входе в Windows (задача планировщика, без прав администратора)
        bool autostartOk = true;
        if (t.system) {
            autostartOk = setAutostart(ch.autostart, t.autostartCmd);
            TLOG("setup: autostart %s -> %s", ch.autostart ? "on" : "off", autostartOk ? "ok" : "failed");
        }
        // Отметка «пройден» — только если настройки записаны: иначе оболочка стартовала бы со стандартными, а ассистент
        // больше не открылся бы (needed() смотрит на user.json и на эту отметку)
        if (written) writeFileUtf8(t.doneMarker, "1");
        step(notify, [autostartOk](InstallState& s) {
            s.done = 4;
            s.finished = true;
            s.autostartOk = autostartOk;
        });
    });
}

} // namespace tahoe::setup
