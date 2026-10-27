# Обновить TahoeShell с GitHub (docs/architecture.md → «GitHub и обновления»). Лежит в папке программы вместе с
# «Обновить TahoeShell.cmd»; его же запускает «Системные настройки» → «Основные» → «Обновление ПО» → «Обновить».
#  1. Последний выпуск — с GitHub (закрытый репозиторий: вход — Git Credential Manager, один раз, окном GitHub).
#  2. Новее, чем в папке программы, — TahoeShell закрывается штатно, программа и config заменяются, TahoeShell
#     запускается снова. Личные настройки (%LOCALAPPDATA%\TahoeShell), шрифты (fonts) и значки Apple (AppleIcons)
#     не трогаются.
# Запуск из распакованного архива выпуска (первый раз на ПК со старой версией без обновлятора) — обновляет папку, где
# лежит установленный TahoeShell (запущенный или из автозапуска), файлами из архива.
param([string]$Target, [switch]$Quiet)
$ErrorActionPreference = 'Stop'
# Ключ входа в GitHub — тот же, что у git (Git Credential Manager; без входа откроет окно GitHub). Запрос — через файл:
# из PowerShell 5 по конвейеру git получает его искажённым («credential missing protocol field»)
function GitHubToken {
    $t = Join-Path $env:TEMP ("tahoe-cred-{0}.txt" -f [guid]::NewGuid())
    [IO.File]::WriteAllText($t, "protocol=https`nhost=github.com`n`n", (New-Object Text.UTF8Encoding $false))
    try { $out = cmd /c "git credential fill < `"$t`"" 2>$null } finally { Remove-Item $t -ErrorAction SilentlyContinue }
    return ($out | Where-Object { $_ -like 'password=*' } | Select-Object -First 1) -replace '^password=', ''
}

[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$here = $PSScriptRoot

function Done([string]$msg, [int]$code = 0) {
    Write-Host ''
    Write-Host $msg
    if (-not $Quiet) { Write-Host ''; Read-Host 'Нажмите Enter, чтобы закрыть' | Out-Null }
    exit $code
}

function VersionOf([string]$dir) {
    $f = Join-Path $dir 'update.json'
    if (Test-Path $f) { try { return [int](Get-Content $f -Raw | ConvertFrom-Json).version } catch {} }
    return 0
}

# Куда ставить: папка программы — где лежат шрифты или значки (установленный TahoeShell), иначе — где TahoeShell
# запущен, иначе — откуда его запускает автозапуск
function FindTarget {
    if ((Test-Path (Join-Path $here 'fonts')) -or (Test-Path (Join-Path $here 'AppleIcons'))) { return $here }
    $p = Get-Process TahoeShell -ErrorAction SilentlyContinue | Where-Object { $_.Path } | Select-Object -First 1
    if ($p) { return Split-Path $p.Path }
    try {
        $xml = [xml](schtasks /query /tn TahoeShell /xml 2>$null | Out-String)
        $cmd = $xml.Task.Actions.Exec.Command
        if ($cmd) { return Split-Path ($cmd.Trim('"')) }
    } catch {}
    return $here
}

try {
    Write-Host 'TahoeShell — обновление'
    Write-Host '-----------------------'
    $info = Get-Content (Join-Path $here 'update.json') -Raw | ConvertFrom-Json
    if (-not $Target) { $Target = FindTarget }
    if (-not (Test-Path (Join-Path $Target 'TahoeShell.exe'))) { Done "Не нашёл TahoeShell.exe в $Target" 1 }
    $current = VersionOf $Target
    Write-Host "Папка программы: $Target"
    Write-Host ("Установлена версия: {0}" -f $(if ($current) { $current } else { 'неизвестно (старая)' }))

    # Последний выпуск на GitHub. Вход — тот же, что у git (Git Credential Manager); без Git — поставить его
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $git -and (Test-Path 'C:\Program Files\Git\cmd\git.exe')) { $env:Path += ';C:\Program Files\Git\cmd'; $git = $true }
    if (-not $git) {
        Write-Host ''
        Write-Host 'Для входа в GitHub нужен Git для Windows (один раз).'
        if ((Read-Host 'Установить его сейчас? (y/n)') -ne 'y') { Done 'Обновление отменено.' 1 }
        winget install --id Git.Git -e --source winget --accept-package-agreements --accept-source-agreements
        $env:Path += ';C:\Program Files\Git\cmd'
    }
    Write-Host 'Проверяю GitHub… (в первый раз откроется окно входа в GitHub)'
    $token = GitHubToken
    if (-not $token) { Done 'Не удалось войти в GitHub.' 1 }
    $h = @{ Authorization = "Bearer $token"; Accept = 'application/vnd.github+json'; 'User-Agent' = 'TahoeShell-update' }
    $rel = Invoke-RestMethod -Headers $h "https://api.github.com/repos/$($info.repo)/releases/latest"
    $latest = [int]($rel.tag_name -replace '^v', '')
    Write-Host "Последняя версия на GitHub: $latest"

    # Откуда брать файлы: архив, из которого запущен обновлятор (если он не старше), или скачать выпуск
    $from = $null
    if ($here -ne $Target -and (Test-Path (Join-Path $here 'TahoeShell.exe')) -and [int]$info.version -ge $latest) {
        $from = $here
        $latest = [int]$info.version
    }
    if ($latest -le $current) { Done "У вас последняя версия ($current)." }
    if (-not $from) {
        $asset = $rel.assets | Where-Object { $_.name -eq 'TahoeShell-update.zip' } | Select-Object -First 1
        if (-not $asset) { Done 'В выпуске нет архива обновления.' 1 }
        $tmp = Join-Path $env:TEMP "TahoeShell-update-$latest"
        if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
        New-Item -ItemType Directory -Force $tmp | Out-Null
        $zip = Join-Path $tmp 'update.zip'
        Write-Host ('Скачиваю {0:N1} МБ…' -f ($asset.size / 1MB))
        # Файл закрытого репозитория: API отвечает переадресацией на временную ссылку — по ней уже без входа
        $req = [Net.HttpWebRequest]::Create("https://api.github.com/repos/$($info.repo)/releases/assets/$($asset.id)")
        $req.Headers.Add('Authorization', "Bearer $token")
        $req.Accept = 'application/octet-stream'
        $req.UserAgent = 'TahoeShell-update'
        $req.AllowAutoRedirect = $false
        $resp = $req.GetResponse()
        $location = $resp.Headers['Location']
        $resp.Close()
        if ($location) { (New-Object Net.WebClient).DownloadFile($location, $zip) }
        else { throw 'GitHub не дал ссылку на архив' }
        $from = Join-Path $tmp 'files'
        New-Item -ItemType Directory -Force $from | Out-Null
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, $from)
    }

    # Закрыть TahoeShell штатно (как «Выйти» в трее): панель задач вернётся, настройки сохранятся
    Write-Host 'Закрываю TahoeShell…'
    Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class TahoeUpd {
    public delegate bool EnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr p);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    public static IntPtr Find(string cls) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((w, p) => {
            var sb = new StringBuilder(64);
            GetClassName(w, sb, sb.Capacity);
            if (sb.ToString() != cls) return true;
            found = w;
            return false;
        }, IntPtr.Zero);
        return found;
    }
}
'@
    $wasRunning = [bool](Get-Process TahoeShell -ErrorAction SilentlyContinue)
    $w = [TahoeUpd]::Find('TahoeShell.App')
    if ($w -ne [IntPtr]::Zero) { [void][TahoeUpd]::PostMessage($w, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) }
    for ($i = 0; $i -lt 80 -and (Get-Process TahoeShell -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 100 }
    Get-Process TahoeShell -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep -Milliseconds 500

    # Заменить программу и config (свои файлы в config, которых нет в выпуске, остаются)
    Write-Host 'Обновляю файлы…'
    Copy-Item (Join-Path $from 'TahoeShell.exe') $Target -Force
    robocopy (Join-Path $from 'config') (Join-Path $Target 'config') /E /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy: ошибка $LASTEXITCODE" }
    foreach ($f in 'update.ps1', 'Обновить TahoeShell.cmd', 'update.json') {
        $src = Join-Path $from $f
        if ((Test-Path $src) -and ((Resolve-Path $src).Path -ne (Join-Path (Resolve-Path $Target).Path $f))) { Copy-Item $src $Target -Force }
    }

    # Запустить снова: через задачу автозапуска (как при входе в Windows), без неё — сам exe
    if ($wasRunning) {
        Write-Host 'Запускаю TahoeShell…'
        schtasks /query /tn TahoeShell 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0) { schtasks /run /tn TahoeShell | Out-Null }
        else { Start-Process (Join-Path $Target 'TahoeShell.exe') -WorkingDirectory $Target }
    }
    Done "Готово: TahoeShell обновлён до версии $latest."
} catch {
    Done "Ошибка: $_" 1
}
