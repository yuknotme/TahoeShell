# Переносной пакет TahoeShell для другого ПК (docs/architecture.md → «Переносная версия»):
#   .\tools\package-portable.ps1 [-Out <папка>] [-IconsFrom <папка AppleIcons>] [-NoIcons] [-NoFonts] [-Zip]
# Собирает <Out>\TahoeShell: программа, настройки по умолчанию (config, без личных user.json), шрифты SF Pro этого ПК (fonts)
# и значки Apple с Mac пользователя (AppleIcons) — на новом ПК ничего ставить отдельно не нужно. Первый запуск
# TahoeShell.exe открывает ассистент настройки (src/setup), потом — оболочку.
# Только для своих компьютеров: шрифты SF Pro и значки Apple — по лицензии Apple, распространять пакет нельзя.
param(
    [string]$Out = (Join-Path $PSScriptRoot '..\dist'),
    [string]$IconsFrom = (Join-Path $env:LOCALAPPDATA 'TahoeShell\AppleIcons'),
    [switch]$NoIcons,
    [switch]$NoFonts,
    [switch]$Zip
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$exe = Join-Path $root 'build\Release\TahoeShell.exe'
if (-not (Test-Path $exe)) { throw "Нет $exe — сначала .\build.ps1" }
New-Item -ItemType Directory -Force $Out | Out-Null
$dest = Join-Path (Resolve-Path $Out).Path 'TahoeShell'
# Папка пакета каждый раз создаётся заново — прежняя стирается целиком. С «-Out <папка, где лежит сам проект>» (например,
# …\Documents) $dest оказался бы папкой проекта: её стирать нельзя. Чужую папку с тем же именем — тоже
if ($dest -eq $root -or $root.StartsWith($dest + '\', [StringComparison]::OrdinalIgnoreCase) -or
    (Test-Path (Join-Path $dest '.git')) -or (Test-Path (Join-Path $dest 'CMakeLists.txt'))) {
    throw "Папка пакета $dest — это сам проект (или его часть): её нельзя стирать. Укажите другой -Out."
}
if ((Test-Path $dest) -and -not (Test-Path (Join-Path $dest 'TahoeShell.exe')) -and (Get-ChildItem $dest -Force | Select-Object -First 1)) {
    throw "В $dest уже лежит что-то, не похожее на прежний пакет (нет TahoeShell.exe): стирать не буду. Укажите другой -Out."
}
if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
New-Item -ItemType Directory -Force $dest | Out-Null

# 1. Программа и настройки по умолчанию. Личных настроек (user.json) в config нет — они в %LOCALAPPDATA%\TahoeShell
Copy-Item $exe $dest
# Крючок сворачивания в программах и его помощники (hook/), 64- и 32-битные
foreach ($f in 'TahoeHook.dll', 'TahoeHook32.dll', 'TahoeHookHost.exe', 'TahoeHookHost32.exe') { Copy-Item (Join-Path $root "build\Release\$f") $dest }
Copy-Item (Join-Path $root 'config') (Join-Path $dest 'config') -Recurse
# Обновлятор (docs/architecture.md → «GitHub и обновления»): «Обновить TahoeShell.cmd» и «Обновление ПО» в настройках
# берут новые выпуски с GitHub. Версия — число коммитов, как у выпусков (tools/release.ps1)
Copy-Item (Join-Path $root 'tools\update.ps1') $dest
Copy-Item (Join-Path $root 'tools\Обновить TahoeShell.cmd') $dest
$remote = (git -C $root remote get-url origin 2>$null)
if ($remote -match 'github\.com[/:]([^/]+)/(.+?)(\.git)?$') {
    # Номер — тот, что вшит в саму программу (CMakeLists.txt): update.json описывает именно этот exe
    $built = [int](Get-Item $exe).VersionInfo.FileBuildPart
    if ($built -le 0) { $built = [int](git -C $root rev-list --count HEAD) }
    $info = [ordered]@{ repo = "$($Matches[1])/$($Matches[2])"; version = $built; tag = '';
                        commit = (git -C $root rev-parse HEAD); date = (Get-Date -Format 's');
                        sha256 = (Get-FileHash $exe -Algorithm SHA256).Hash }
    [IO.File]::WriteAllText((Join-Path $dest 'update.json'), ($info | ConvertTo-Json), (New-Object Text.UTF8Encoding $false))
}

# 2. Шрифты: SF Pro (переменный — с символами SF Symbols), SF Pro Text и SF Pro Display — прямые начертания (курсив
#    оболочке не нужен). Программа берёт их из папки fonts сама, в Windows не устанавливает (render/Draw2D → appFontCollection)
if (-not $NoFonts) {
    $fontDirs = @("$env:WINDIR\Fonts", (Join-Path $env:LOCALAPPDATA 'Microsoft\Windows\Fonts'))
    $fonts = foreach ($d in $fontDirs) {
        if (Test-Path $d) {
            Get-ChildItem $d -File | Where-Object { $_.Name -eq 'SF-Pro.ttf' -or ($_.Name -match '^SF-Pro-(Text|Display)-[A-Za-z]+\.otf$' -and $_.Name -notmatch 'Italic') }
        }
    }
    $fonts = $fonts | Sort-Object Name -Unique
    if (-not $fonts) { Write-Warning 'Шрифтов SF Pro на этом ПК нет — пакет будет со шрифтом Windows' }
    else {
        New-Item -ItemType Directory -Force (Join-Path $dest 'fonts') | Out-Null
        $fonts | ForEach-Object { Copy-Item $_.FullName (Join-Path $dest 'fonts') }
        Write-Host ("Шрифты: {0} файлов, {1:N0} МБ" -f $fonts.Count, (($fonts | Measure-Object Length -Sum).Sum / 1MB))
    }
}

# 3. Значки Apple (выгрузка с Mac пользователя) — без кэша перекрашенных значков, проб и журналов выгрузки
if (-not $NoIcons) {
    if (-not (Test-Path (Join-Path $IconsFrom 'index-Default.json'))) {
        Write-Warning "Нет выгрузки значков Apple в $IconsFrom — пакет будет со значками Windows"
    } else {
        $iconsDest = Join-Path $dest 'AppleIcons'
        robocopy $IconsFrom $iconsDest /E /XD cache probe* /XF 'log-*.txt' 'appstore-misses.json' /MT:16 /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "robocopy: ошибка $LASTEXITCODE" }
        $files = Get-ChildItem $iconsDest -Recurse -File
        Write-Host ("Значки Apple: {0:N0} файлов, {1:N0} МБ" -f $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB))
    }
}

# 4. Вернуть панель задач и удалить
Set-Content -Encoding ASCII (Join-Path $dest 'restore-taskbar.cmd') "@echo off`r`n""%~dp0TahoeShell.exe"" --restore-taskbar`r`n"
$uninstall = @'
@echo off
chcp 65001 >nul
echo TahoeShell: remove autostart, quit and restore the Windows taskbar.
echo TahoeShell: убрать из автозапуска, закрыть и вернуть панель задач Windows.
"%~dp0TahoeShell.exe" --autostart off
rem The administrator helper task (asks Windows for administrator rights once) - only if it exists
schtasks /query /tn "TahoeShell Elevated" >nul 2>&1 && "%~dp0TahoeShell.exe" --elevated-helper off
taskkill /im TahoeShell.exe >nul 2>&1
timeout /t 2 /nobreak >nul
taskkill /im TahoeShell.exe /f >nul 2>&1
"%~dp0TahoeShell.exe" --restore-taskbar
choice /m "Delete settings (%LOCALAPPDATA%\TahoeShell)? / Удалить настройки"
if errorlevel 2 goto done
rd /s /q "%LOCALAPPDATA%\TahoeShell"
:done
echo Done. You can now delete this folder. / Готово — папку можно удалить.
pause
'@
# cmd.exe читает UTF-8 только без метки в начале (с ней ломается первая строка), русский текст — после chcp 65001
[IO.File]::WriteAllText((Join-Path $dest 'uninstall.cmd'), ($uninstall -replace "`r?`n", "`r`n"), (New-Object Text.UTF8Encoding $false))

$readme = @'
TahoeShell — Dock и строка меню macOS Tahoe для Windows 11

Запуск: дважды щёлкните TahoeShell.exe. В первый раз откроется ассистент настройки (язык, оформление, Dock, запуск
вместе с Windows), потом — сама оболочка. Ничего ставить не нужно: шрифты и значки лежат в этой папке.

• Папку лучше положить туда, где она останется (например, C:\TahoeShell или «Документы»): запуск вместе с Windows
  запоминает, где лежит программа. Переместили папку — запустите TahoeShell.exe ещё раз.
• Настроить потом — «Системные настройки» (значок шестерёнки в Dock), Spotlight — Alt + Пробел.
• Выйти — значок TahoeShell в трее → «Выйти» или Ctrl + Alt + Shift + Q. Панель задач Windows вернётся сама.
• Если панель задач не вернулась — restore-taskbar.cmd. Удалить — uninstall.cmd.
• Windows может предупредить, что программа неизвестна (SmartScreen): «Подробнее» → «Выполнить в любом случае».
  Антивирус иногда ошибочно принимает TahoeShell за вирус — тогда добавьте папку в исключения.
• Перед запуском закройте MyDockFinder и похожие программы — они тоже прячут панель задач.

Только для личного использования: шрифты SF Pro и значки Apple принадлежат Apple, пакет нельзя распространять.

TahoeShell — the macOS Tahoe Dock and menu bar for Windows 11

Double-click TahoeShell.exe. The first time, the setup assistant opens (language, appearance, Dock, start with Windows),
then the shell itself. Nothing to install: fonts and icons are in this folder. To quit: TahoeShell tray icon → Quit, or
Ctrl + Alt + Shift + Q. If the taskbar doesn't come back — restore-taskbar.cmd; to remove — uninstall.cmd.
Personal use only: SF Pro fonts and Apple icons belong to Apple.
'@
Set-Content -Encoding UTF8 (Join-Path $dest 'README.txt') $readme

$all = Get-ChildItem $dest -Recurse -File
Write-Host ("Пакет: {0} — {1:N0} файлов, {2:N0} МБ" -f $dest, $all.Count, (($all | Measure-Object Length -Sum).Sum / 1MB))

# 5. Архив (tar из Windows: быстрее Compress-Archive на десятках тысяч мелких файлов). Именно из System32: просто «tar»
#    из PATH может оказаться tar из Git, а он zip не умеет и молча пишет под именем .zip обычный tar
if ($Zip) {
    $zipPath = Join-Path (Split-Path $dest) 'TahoeShell.zip'
    if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
    $tar = Join-Path $env:SystemRoot 'System32\tar.exe'
    if (-not (Test-Path $tar)) { throw "Нет $tar — архив не собрать" }
    Push-Location (Split-Path $dest)
    try { & $tar -a -c -f $zipPath TahoeShell } finally { Pop-Location }
    if ($LASTEXITCODE -ne 0) { throw "tar: ошибка $LASTEXITCODE" }
    Write-Host ("Архив: {0} — {1:N0} МБ" -f $zipPath, ((Get-Item $zipPath).Length / 1MB))
}
