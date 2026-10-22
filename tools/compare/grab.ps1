# Снимок монитора как у «Ножниц» (Windows.Graphics.Capture, с окнами TahoeShell): TahoeShell.exe --grab-screen
#   powershell -File grab.ps1 <выход.png> [задержка мс]
param([string]$Out, [int]$DelayMs = 0)
if ($DelayMs -gt 0) { Start-Sleep -Milliseconds $DelayMs }
$exe = Join-Path $PSScriptRoot "..\..\build\Release\TahoeShell.exe"
$p = Start-Process $exe -ArgumentList @('--grab-screen', "`"$Out`"") -PassThru -Wait
if ($p.ExitCode -ne 0) { Write-Output "grab failed: $($p.ExitCode)" } else { Write-Output $Out }
