# TahoeShell — правила проекта

Нативная замена панели задач Windows: Dock и Menu Bar в стиле macOS Tahoe 26 (Liquid Glass).
Пользователь — не программист. Объяснять простыми словами, решения принимать самому,
спрашивать только то, что реально зависит от его вкуса или его компьютера.

## Главный критерий
«Ощущается как Mac»: физика пружин, тайминги, реакция на курсор, логика поведения.
Пиксельное сходство — второе. Если на Windows что-то невозможно сделать как на Mac —
делаем ближайший честный аналог и пишем разницу в `docs/architecture.md` → «Отличия от macOS».

## Стек
C++20, Win32, CMake (из VS Build Tools 2022), Direct3D 11 + DirectComposition + Direct2D/DirectWrite,
HLSL (компиляция в рантайме через d3dcompiler_47, исходник вшит в exe; горячая перезагрузка из `shaders/`),
C++/WinRT (из Windows SDK) для Windows.Graphics.Capture. Внешних зависимостей нет — JSON-парсер свой.

## Сборка и запуск
- `.\build.ps1` — сборка Release в `build\`. `.\build.ps1 -Debug` — отладочная. Рядом с exe — крючок сворачивания
  `TahoeHook.dll` / `TahoeHook32.dll` и помощники `TahoeHookHost(32).exe` (`hook/`, 32-битные — своя сборка Win32 в
  `build\hook32`). Программам помощники дают копию с отпечатком в имени (`%LOCALAPPDATA%\TahoeShell\hook`) — файл рядом с
  exe свободен; занятые exe (оболочка и помощники работают) при пересборке — переименовать.
  Помощник для программ администратора — задание «TahoeShell Elevated»: оболочка при запуске сама просит Windows его
  создать, если его нет (один раз; отказ запоминается); вручную — `TahoeShell.exe --elevated-helper on|off` (из Claude
  Code — только сам пользователь).
- `.\run.ps1` — запуск (через watchdog; если есть задача автозапуска — через неё, `schtasks /run /tn TahoeShell`: из
  программы-пакета MSIX, например Claude Code, оболочка иначе пишет настройки в отдельную копию AppData пакета).
  Выход — иконка в трее → «Выйти», или `Ctrl+Alt+Shift+Q`; перезапуск — там же «Перезапустить», или `Ctrl+Alt+Shift+R`
  (рабочий процесс выходит с `kExitRestart`, watchdog сразу запускает новый).
- `.\stop.ps1` — штатно закрыть запущенный TahoeShell (нужно перед пересборкой: exe занят).
- Проверка картинки без мыши: `TahoeShell.exe --child --config <папка> --shaders <папка> --snapshot out.png
  [--hover 0.5] [--open-menu N] [--open-cc [wifi|sound|display|bluetooth|ethernet|stats|about]] [--backdrop обои.png] --exit-after`
  → out.png (Dock), out-menubar.png, out-menu.png, out-cc.png (+ out-cc.txt — где окно на экране), out-about.png.
  `--backdrop` — стекло видит эту картинку вместо рабочего стола (сравнение с Mac на тех же обоях). Работает, только
  пока основной TahoeShell остановлен (`.\stop.ps1`).
- `--no-user` — стандартные настройки `config/` без личных (user.json): снимок Dock размера Mac для сравнения.
- Живой экран как его видит пользователь: `TahoeShell.exe --grab-screen out.png` (Windows.Graphics.Capture).
  Скриншоты удалённого управления и GDI окна TahoeShell (DirectComposition) не видят.
  При `screenCapture: "hidden"` обычные скриншоты наши окна не видят (WDA_EXCLUDEFROMCAPTURE).
- Самопроверка: `TahoeShell.exe --child --config <папка> --shaders <папка> --self-test <папка>\` → selftest.log и снимки
  всех окон (~5 мин). **Быстрая** — `--only genie,spotlight`: только эти разделы (по началу имени; «покой» в начале и итог —
  всегда), секунды вместо минут. Разделы: dock-hover, dock-menu, dock-drag, dock-autohide, immersive, dock-edges, dock-size,
  control-center, tray, tray-menu, tray-foreign, taskbar, appbar, window-fit, jumplist, dock-settings-menu, dock-adopt, genie, minimize-hook, window-transition, window-shadow, dock-hide, switcher, expose, stacks, settings-app, cc-elements, cc-edit,
  desktop-menu, menus, spotlight, menubar, dock-recents, window-prefs, leaks, about, language; шагов и секунд у каждого —
  первая строка selftest.log. `tray-menu` сам запускает «программу» со значками трея (`--test-tray-app <журнал>`, отдельный
  процесс с меню Win32), чужие значки не трогает; `tray-foreign` открывает меню Discord, Steam, EarTrumpet, если они
  запущены (у Steam выбирает «Friends»); `appbar` на миг отнимает у Проводника резерв строки меню; `taskbar` на миг выключает
  автоскрытие панели задач (как «Параметры» Windows) и ждёт, что оболочка включит его снова.
  Новый раздел — `section("имя")` в `App::startSelfTest`; раздел не опирается на то, что сделали до него другие. `--appearance light|dark` — оформление только в памяти (user.json не трогается); так же `--accent purple|…`
  (цвет акцента) и `--icon-style dark|clear|tinted` (стиль значков Apple).
- «Джинн» без предупреждения (окно сворачивает сама программа, как Discord/Steam своими кнопками):
  `TahoeShell.exe --child --config <папка> --shaders <папка> --genie-lab <папка>` → lab.log (по кадрам композитора: пустые
  кадры, «призрак», время до картинки) и листы кадров *-frames.png. Только пока основной TahoeShell остановлен
  (`docs/architecture.md` → «Сворачивание окон в Dock»). `TAHOE_LAB_ONLY=desk` (переменная окружения) — только способы,
  чьё название так начинается (повторы одного случая); `ext-explorer`, `ext-zen`, `ext-user-zen` — окна настоящих программ
  (открывает их сама; `ext-user-zen` берёт открытый браузер пользователя, не двигая и не закрывая); `hook-*` / `nohook-*` —
  программа сворачивает себя сама с крючком сворачивания и без. Окно «поверх всех» пользователя (Claude) накрывает окно
  лаборатории — счётчик миганий в SUMMARY тогда не видит фона; мигание — середина «W», потом не «W», потом снова «W».
- Открытие и закрытие окон (`ui/WindowTransition`, крючок в `hook/`, `docs/architecture.md` → «Открытие и закрытие окон»): менялись —
  `--only window-transition,minimize-hook`; в журнале каждое окно — строка `window transition: <окно> opening|closing - <ответ>`.
- Проверки — по делу: пользователь просил не тратить по 10–20 минут. После правки — быстрая самопроверка разделов, которые
  она задевает (`--only`, на английском — язык ПК пользователя), и лаборатория с `TAHOE_LAB_ONLY`, если менялся «Джинн».
  Полная самопроверка — только если быстрая показала серьёзную поломку (пользователь: «если что-то ломается сильно —
  уже потом полную»).
- Выдача Spotlight: `TahoeShell.exe --config <папка> --search-check out.txt "запрос" …` → первые результаты с баллами
  (`docs/architecture.md` → «Spotlight: поиск»).
- Меню строки меню для запущенной программы (как их соберёт оболочка — профиль, Win32-меню, UI Automation, Finder):
  `TahoeShell.exe --config <папка> [--lang en] --menu-check out.txt <программа.exe|desktop> ["Меню>Пункт" …]` → все меню
  с серыми пунктами, галочками и сочетаниями; пункты из аргументов выполняются (настоящая команда программы). Без мыши.
- Расставить мониторы без мыши (как перетаскивание в «Дисплеях»): `TahoeShell.exe --display-position \\.\DISPLAY2 <x> <y>`
  → `display-log.txt`; основной монитор — всегда в (0, 0).
- Замер плавности «Системных настроек»: `TahoeShell.exe --app settings --config <папка> --shaders <папка> --bench out.txt`
  → время кадра прокрутки и изменения высоты окна, по частям кадра (`docs/architecture.md` → «Системные настройки»).
- Ассистент первого запуска (`src/setup`, `docs/architecture.md` → «Ассистент первого запуска и переносная версия»):
  открывается сам, если нет ни user.json, ни отметки `setup-done`; `--setup` — открыть и при готовых настройках. Снимок
  шага: `TahoeShell.exe --app setup --config <папка> --shaders <папка> --snapshot out.png --pane hello|language|appearance|
  dock|extras|install|done [--appearance light|dark] [--lang en] [--backdrop обои.jpg] --exit-after`; самопроверка —
  `--app setup … --self-test <папка>` (~25 с, систему и user.json не трогает, личные настройки не читает).
- Переносной пакет для другого ПК: `.\tools\package-portable.ps1 [-Zip]` → `dist\TahoeShell` (программа, config, шрифты
  SF Pro этого ПК, значки Apple; только для своих компьютеров). Проверка «как на новом ПК» на этом: переменная окружения
  `TAHOE_PORTABLE_TEST=1` — шрифты SF Pro Windows и своя выгрузка значков не видны, всё из папки программы.
- Язык: `--lang ru|en` — язык интерфейса только в памяти (снимки и самопроверка без него — русские). Английская
  самопроверка пишет непереведённые строки в `lang-missing.txt`. Строки — русские в коде, английские в
  `config/lang/en.json` (`docs/architecture.md` → «Язык интерфейса»); новые строки ищет `tools/i18n/strings.py`.
- Значки программ этого ПК, которых нет на Mac (`docs/architecture.md` → «Значки Apple»): `--mac-icons-script <файл>` —
  скрипт для Mac со списком программ, `--import-mac-icons <zip> [папка]` — принять архив с Mac (в выгрузку или в папку для
  проверки), `--appstore-check <папка>` —
  поиск App Store на известных программах (сеть; выгрузку пользователя не трогает). Название папки в `--self-test` в
  кавычках — с двойной `\\` на конце, иначе кавычка экранируется.
- GitHub и обновления (`docs/architecture.md` → «GitHub и обновления»): коммит на main сам уходит на GitHub и
  выпускается (`tools/git-hooks/post-commit` → `tools/release.ps1`, журнал `build-release\release.log`); выпуск вручную —
  `powershell -ExecutionPolicy Bypass -File tools\release.ps1 [-Force]`. Второй ПК обновляется «Обновление ПО» в
  настройках или «Обновить TahoeShell.cmd» (`tools/update.ps1`).
- Перед запуском нужно закрыть MyDockFinder — он тоже прячет панель задач и конфликтует.

## Правила кода
- Все магические числа анимаций и размеров — только в `config/motion.json` и `config/theme.json`
  (с описанием в `docs/motion-spec.md`). В коде — только значения по умолчанию, совпадающие с конфигом.
- Конфиги перечитываются на лету при сохранении файла — так подбираем тайминги.
- Одна пружина на весь проект: `core/Spring.h` (аналитическое решение, прерываемая, наследует скорость).
- Рендерим только когда что-то изменилось. В простое — ноль кадров, поток спит в MsgWait.
- Никаких опросов по таймеру там, где есть событие (WinEvent, shell hook, WGC FrameArrived).
- Если не уверены, что API Windows работает так, как думаем, — сначала прототип, потом код.
- Поток окон — STA: вызовы WinRT/COM (захват WGC, шелл) ждут ответа системы и при этом прокачивают сообщения,
  так что наш же код может войти сам в себя. Не вызывать их посреди обхода списков; запуск и остановку захватов
  окон — только через очередь `WindowCaptures::service()`; обработчики событий — с защитой от повторного входа.
  (Так зависало сворачивание окон: один захват останавливался дважды.) Сами `Close()` захватов — только в фоновом
  потоке (`CaptureWorker::closer` в WindowCapture.cpp; запуск — так же, `starter`): у уничтоженного окна системный вызов может не вернуться никогда,
  а в потоке окон это вложенная очередь сообщений — события идут, кадры нет, и сторож этого не видит.
- Комментарии — по-русски. Идентификаторы — по-английски.
- Панель задач Windows обязана вернуться при любом выходе: обычный выход, падение (watchdog),
  `--restore-taskbar`.

## Структура
См. `docs/architecture.md`. Анимации — `docs/motion-spec.md`. Новые окна, приложения (Finder) и элементы — по правилам
`docs/design-system.md` (геометрия, стекло, текст, цвет, движение, готовые элементы, рецепт нового приложения).
