# Сборка TahoeShell. Использование: .\build.ps1 [-Debug] [-Clean]
param([switch]$Debug, [switch]$Clean)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Не найдены Visual Studio Build Tools с компонентом C++.' }
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$build = Join-Path $root 'build'
if ($Clean -and (Test-Path $build)) { Remove-Item -Recurse -Force $build }
$config = if ($Debug) { 'Debug' } else { 'Release' }
& $cmake -S $root -B $build -G 'Visual Studio 17 2022' -A x64 | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
& $cmake --build $build --config $config -- /nologo /verbosity:minimal | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
Write-Host "OK: $build\$config\TahoeShell.exe"
