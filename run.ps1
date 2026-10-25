# Запуск TahoeShell с конфигами и шейдерами прямо из папки проекта (правки применяются на лету).
param([switch]$Debug)
$root = $PSScriptRoot
$config = if ($Debug) { 'Debug' } else { 'Release' }
$exe = Join-Path $root "build\$config\TahoeShell.exe"
if (-not (Test-Path $exe)) { throw "Сначала соберите: .\build.ps1" }
# Есть задача автозапуска («Запускать при входе в систему») — запускаем через неё: тогда оболочка видит те же
# настройки, что при входе в Windows. Запущенная из программы-пакета (Claude Code — пакет MSIX) напрямую, она писала бы
# свои настройки в отдельную копию %LOCALAPPDATA% этого пакета (24.10.2026: так разошлись Dock и значки Apple)
if (-not $Debug) {
    schtasks /query /tn TahoeShell *> $null
    if ($LASTEXITCODE -eq 0) {
        schtasks /run /tn TahoeShell | Out-Null
        return
    }
}
Start-Process $exe -ArgumentList @('--config', "`"$root\config`"", '--shaders', "`"$root\shaders`"")
