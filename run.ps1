# Запуск TahoeShell с конфигами и шейдерами прямо из папки проекта (правки применяются на лету).
param([switch]$Debug)
$root = $PSScriptRoot
$config = if ($Debug) { 'Debug' } else { 'Release' }
$exe = Join-Path $root "build\$config\TahoeShell.exe"
if (-not (Test-Path $exe)) { throw "Сначала соберите: .\build.ps1" }
Start-Process $exe -ArgumentList @('--config', "`"$root\config`"", '--shaders', "`"$root\shaders`"")
