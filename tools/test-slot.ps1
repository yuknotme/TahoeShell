# Очередь проверок для параллельных сессий Claude (каждая — в своей копии проекта, git worktree).
#
# TahoeShell на компьютере может работать только один (мьютекс Local\TahoeShell.Child): второй — самопроверка, снимок,
# лаборатория — сразу выходит. Поэтому всё, что запускает TahoeShell, — по очереди, через этот скрипт: ждёт слот, штатно
# останавливает оболочку пользователя, запускает своё, ждёт конца и запускает оболочку пользователя обратно (задание
# «TahoeShell» — его сборка из основной папки, не из копии).
#
#   & tools\test-slot.ps1 -Exe <путь к TahoeShell.exe> -Arguments @('--child', '--config', ..., '--self-test', '<папка>\')
#
# Вывод — код выхода программы и сколько ждали слот. Слот держится, пока скрипт работает; упал — освобождается сам.
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string[]]$Arguments,
    [int]$TimeoutMin = 30
)
$root = Split-Path -Parent $PSScriptRoot
$slot = New-Object System.Threading.Mutex($false, 'Local\TahoeShell.TestSlot')
$wait = [Diagnostics.Stopwatch]::StartNew()
$got = $false
try {
    try { $got = $slot.WaitOne([TimeSpan]::FromMinutes($TimeoutMin)) }
    catch [System.Threading.AbandonedMutexException] { $got = $true } # прошлый владелец упал — слот наш
    if (-not $got) { throw "test slot: waited $TimeoutMin min, still busy" }
    "test slot: waited $([int]$wait.Elapsed.TotalSeconds) s"
    # Оболочку, которую только что запустил прошлый прогон (schtasks — асинхронно), просьба закрыться может не застать: окно
    # ещё не создано. Поэтому — повторять, пока процессов нет (до 15 с); иначе следующий запуск сразу выходит с кодом 5
    for ($i = 0; $i -lt 150 -and (Get-Process TahoeShell -ErrorAction SilentlyContinue); $i++) {
        if ($i % 10 -eq 0) { & (Join-Path $root 'stop.ps1') | Out-Null }
        Start-Sleep -Milliseconds 100
    }
    $run = [Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru -Wait
    "test slot: exit $($p.ExitCode) after $([int]$run.Elapsed.TotalSeconds) s"
} finally {
    if ($got) {
        # Оболочка пользователя — обратно (его сборка, его настройки)
        schtasks /query /tn TahoeShell 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0) { schtasks /run /tn TahoeShell | Out-Null }
        $slot.ReleaseMutex()
    }
    $slot.Dispose()
}
