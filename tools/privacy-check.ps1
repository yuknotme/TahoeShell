# Что Windows записала о работающих микрофоне и камере — то же, что читает остров (PrivacyWatcher, IslandSources.cpp).
# Запуск на ПК, где остров не видит микрофон: включить микрофон в Discord (или камеру), потом
#   powershell -ExecutionPolicy Bypass -File tools\privacy-check.ps1
# Пишет privacy-check.txt на рабочий стол. «СЕЙЧАС» — начало без конца: такая строка и включает точку острова.
$out = Join-Path ([Environment]::GetFolderPath('Desktop')) 'privacy-check.txt'
$base = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore'
$lines = @("privacy-check $(Get-Date -Format s)", "Windows: $((Get-CimInstance Win32_OperatingSystem).Caption) $([Environment]::OSVersion.Version)", '')
foreach ($cap in 'microphone', 'webcam') {
    $lines += "== $cap  (разрешено всем: $((Get-ItemProperty "$base\$cap" -ErrorAction SilentlyContinue).Value))"
    $np = (Get-ItemProperty "$base\$cap\NonPackaged" -ErrorAction SilentlyContinue).Value
    $lines += "   программам без пакета: $np"
    foreach ($k in @(Get-ChildItem "$base\$cap" -ErrorAction SilentlyContinue) + @(Get-ChildItem "$base\$cap\NonPackaged" -ErrorAction SilentlyContinue)) {
        if ($k.PSChildName -eq 'NonPackaged') { continue }
        $p = Get-ItemProperty $k.PSPath -ErrorAction SilentlyContinue
        $start = [uint64]$p.LastUsedTimeStart; $stop = [uint64]$p.LastUsedTimeStop
        if (-not $start) { continue }
        $when = [DateTime]::FromFileTime([int64]$start).ToString('dd.MM HH:mm:ss')
        $state = if ($stop -eq 0) { 'СЕЙЧАС' } else { 'было ' + $when }
        $lines += "   $state  $($k.PSChildName)"
    }
    $lines += ''
}
$lines += '== процессы Discord'
$lines += (Get-Process Discord -ErrorAction SilentlyContinue | ForEach-Object { "   $($_.Id) $($_.Path)" })
$lines += ''
$lines += "== TahoeShell: $((Get-Process TahoeShell -ErrorAction SilentlyContinue | Select-Object -First 1).Path)"
$lines | Out-File -Encoding utf8 $out
"Готово: $out"
