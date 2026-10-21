# Снимки живого Dock над тестовыми обоями (build\glass-test\glass-*.png из tools\compare\glass-pattern.py):
# останавливает TahoeShell, по очереди ставит обои Windows, снимает через --snapshot в build\snap\<имя>.png,
# возвращает обои и запускает оболочку. Если обои у пользователя — слайд-шоу или Spotlight, смена может не сработать.
#   .\tools\snapshot-wallpapers.ps1
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Add-Type -Namespace TahoeWP -Name W -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool SystemParametersInfo(uint a, uint b, string c, uint d);
'@
$cur = (Get-ItemProperty 'HKCU:\Control Panel\Desktop').WallPaper
Write-Output "current wallpaper: $cur"
& "$root\stop.ps1"
Start-Sleep -Milliseconds 800
foreach ($name in @('white', 'black', 'tones', 'ruler')) {
    $wp = "$root\build\glass-test\glass-$name.png"
    [TahoeWP.W]::SystemParametersInfo(20, 0, $wp, 3) | Out-Null   # SPI_SETDESKWALLPAPER, SPIF_UPDATEINIFILE|SPIF_SENDCHANGE
    Start-Sleep -Milliseconds 1500
    $p = Start-Process -FilePath "$root\build\Release\TahoeShell.exe" -ArgumentList @('--child', '--config', "`"$root\config`"", '--shaders', "`"$root\shaders`"", '--snapshot', "`"$root\build\snap\$name.png`"", '--exit-after') -PassThru
    if (-not $p.WaitForExit(20000)) { $p.Kill(); Write-Output "timeout $name" }
    Write-Output "shot $name exit=$($p.ExitCode)"
}
[TahoeWP.W]::SystemParametersInfo(20, 0, $cur, 3) | Out-Null
Start-Sleep -Milliseconds 500
& "$root\run.ps1"
Write-Output "restored: $((Get-ItemProperty 'HKCU:\Control Panel\Desktop').WallPaper)"
