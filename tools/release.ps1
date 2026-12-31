# Выпуск TahoeShell на GitHub (docs/architecture.md → «GitHub и обновления»): собрать последний коммит и выложить
# выпуском (Release) с архивом TahoeShell-update.zip — из него обновляется второй ПК (tools/update.ps1).
#   .\tools\release.ps1 [-Force]
# Запускается сам после каждого коммита на main (tools/git-hooks/post-commit), журнал — build-release\release.log.
# Собирается ровно закоммиченное: отдельная копия проекта build-release\src (git worktree) и своя папка сборки
# build-release\out — незакоммиченные правки в выпуск не попадают, запущенную оболочку (build\Release) сборка не трогает.
# В архиве только программа, стандартные настройки (config) и обновлятор — без шрифтов SF Pro и значков Apple.
# -Force — выложить заново, даже если выпуск этой версии уже есть.
param([switch]$Force)
$ErrorActionPreference = 'Stop'
# Ключ входа в GitHub — тот же, что у git (Git Credential Manager; без входа откроет окно GitHub). Запрос — через файл:
# из PowerShell 5 по конвейеру git получает его искажённым («credential missing protocol field»)
function GitHubToken {
    $t = Join-Path $env:TEMP ("tahoe-cred-{0}.txt" -f [guid]::NewGuid())
    [IO.File]::WriteAllText($t, "protocol=https`nhost=github.com`n`n", (New-Object Text.UTF8Encoding $false))
    try { $out = cmd /c "git credential fill < `"$t`"" 2>$null } finally { Remove-Item $t -ErrorAction SilentlyContinue }
    return ($out | Where-Object { $_ -like 'password=*' } | Select-Object -First 1) -replace '^password=', ''
}

# Запрос к GitHub с повтором: ошибки сервера (5xx) и обрывы сети у GitHub бывают и проходят сами. Отказ по делу (4xx) —
# сразу ошибка
function Retry([scriptblock]$Action, [int]$Times = 4) {
    for ($i = 1; ; $i++) {
        try { return & $Action } catch {
            $code = 0
            try { $code = [int]$_.Exception.Response.StatusCode } catch {}
            if ($i -ge $Times -or ($code -ge 400 -and $code -lt 500)) { throw }
            Write-Host "GitHub: не вышло (код ${code}, $($_.Exception.Message)) — повтор $i из $($Times - 1)"
            Start-Sleep -Seconds (5 * $i)
        }
    }
}

$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
# Из хука git: его GIT_DIR / GIT_INDEX_FILE указывают на основной индекс — копию проекта (worktree) они ломают
foreach ($v in 'GIT_DIR', 'GIT_INDEX_FILE', 'GIT_WORK_TREE', 'GIT_PREFIX') { Remove-Item "Env:$v" -ErrorAction SilentlyContinue }
$work = Join-Path $root 'build-release'
New-Item -ItemType Directory -Force $work | Out-Null

# Два коммита подряд — второй выпуск ждёт первого (одна папка сборки)
$mutex = New-Object System.Threading.Mutex($false, 'Local\TahoeShellRelease')
[void]$mutex.WaitOne()
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Write-Host "== $(Get-Date -Format 's')"
    $sha = (git -C $root rev-parse HEAD).Trim()
    $count = [int](git -C $root rev-list --count HEAD).Trim()
    # В опубликованной v281 два коммита после v280.
    $base281 = '0feb368318bc1c5c482816734db22283cf84873b'
    git -C $root merge-base --is-ancestor $base281 HEAD
    if ($LASTEXITCODE -eq 0) {
        $count = 281 + [int](git -C $root rev-list --count "$base281..HEAD").Trim()
        if ($LASTEXITCODE) { throw 'Не удалось получить номер выпуска' }
    }
    $tag = "v$count"
    $remote = (git -C $root remote get-url origin).Trim()
    if ($remote -notmatch 'github\.com[/:]([^/]+)/(.+?)(\.git)?$') { throw "origin — не GitHub: $remote" }
    $repo = "$($Matches[1])/$($Matches[2])"

    # Вход в GitHub — тот же, что у git push
    $token = GitHubToken
    if (-not $token) { throw 'Нет входа в GitHub (git credential fill)' }
    $api = "https://api.github.com/repos/$repo"
    $h = @{ Authorization = "Bearer $token"; Accept = 'application/vnd.github+json'; 'User-Agent' = 'TahoeShell-release' }

    $exists = $null
    # «Такого выпуска нет» — только ответ 404. Сбой сервера за «нет» не принимать: собрали бы и выложили поверх готового
    try { $exists = Retry { Invoke-RestMethod -Headers $h "$api/releases/tags/$tag" } } catch {
        $code = 0
        try { $code = [int]$_.Exception.Response.StatusCode } catch {}
        if ($code -ne 404) { throw }
    }
    if ($exists -and -not $Force) { Write-Host "Выпуск $tag уже есть"; return }
    $prev = $null
    try { $prev = Invoke-RestMethod -Headers $h "$api/releases/latest" } catch {}

    # Копия проекта на этом коммите (первый раз — создать, потом — только перейти: сборка дособирает изменённое)
    $src = Join-Path $work 'src'
    if (-not (Test-Path (Join-Path $src '.git'))) { git -C $root worktree add --detach $src $sha | Out-Host }
    else { git -C $src checkout --detach --force $sha | Out-Host }
    if ($LASTEXITCODE -ne 0) { throw 'git worktree: не удалось' }

    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
    $cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    $out = Join-Path $work 'out'
    # Номер версии — в сам exe (CMakeLists.txt → TahoeVersion.h): обновлятор сверяет установленную программу по нему
    & $cmake -S $src -B $out -G 'Visual Studio 17 2022' -A x64 "-DTAHOE_VERSION_OVERRIDE=$count" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'cmake: настройка не удалась' }
    & $cmake --build $out --config Release -- /nologo /verbosity:minimal | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'сборка не удалась' }

    # Пакет обновления: программа, config, обновлятор и сведения о версии
    $pkg = Join-Path $work 'pkg'
    if (Test-Path $pkg) { Remove-Item -Recurse -Force $pkg }
    New-Item -ItemType Directory -Force $pkg | Out-Null
    Copy-Item (Join-Path $out 'Release\TahoeShell.exe') $pkg
    $built = [int](Get-Item (Join-Path $pkg 'TahoeShell.exe')).VersionInfo.FileBuildPart
    if ($built -ne $count) { throw "в собранной программе версия $built, а не $count" }
    # Крючок сворачивания в программах и его помощники (hook/), 64- и 32-битные
    foreach ($f in 'TahoeHook.dll', 'TahoeHook32.dll', 'TahoeHookHost.exe', 'TahoeHookHost32.exe') { Copy-Item (Join-Path $out "Release\$f") $pkg }
    Copy-Item (Join-Path $src 'config') (Join-Path $pkg 'config') -Recurse
    Copy-Item (Join-Path $src 'tools\update.ps1') $pkg
    Copy-Item (Join-Path $src 'tools\Обновить TahoeShell.cmd') $pkg
    & (Join-Path $src 'tools\write-update-manifest.ps1') -Directory $pkg -Repository $repo -Version $count -Commit $sha
    $zip = Join-Path $work 'TahoeShell-update.zip'
    if (Test-Path $zip) { Remove-Item -Force $zip }
    # Встроенный zip .NET: tar в PATH может оказаться tar из Git, который zip не умеет
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($pkg, $zip)
    & (Join-Path $src 'tools\write-public-release.ps1') -Archive $zip

    # Что нового — заголовки коммитов с прошлого выпуска
    $range = if ($prev -and $prev.target_commitish -match '^[0-9a-f]{40}$') { "$($prev.target_commitish)..$sha" } else { "-20 $sha" }
    $notes = (git -C $root log --format='- %s' $range.Split(' ')) -join "`n"
    # Выпуск — сначала черновиком, публикуется только с загруженным архивом. Раньше он публиковался сразу, и сбой загрузки
    # оставлял «последний выпуск» без архива: второй ПК не мог обновиться, а повторный запуск отвечал «выпуск уже есть».
    # Черновики этого же номера от прошлой неудачи — убрать (по метке их не найти: метка появляется при публикации)
    $list = Retry { Invoke-RestMethod -Headers $h "$api/releases?per_page=30" }
    foreach ($d in @($list | Where-Object { $_.draft -and $_.tag_name -eq $tag })) {
        Retry { Invoke-RestMethod -Method Delete -Headers $h "$api/releases/$($d.id)" } | Out-Null
    }
    if ($exists) { Retry { Invoke-RestMethod -Method Delete -Headers $h "$api/releases/$($exists.id)" } | Out-Null }
    $body = @{ tag_name = $tag; target_commitish = $sha; name = "TahoeShell $count"; body = $notes; draft = $true } | ConvertTo-Json
    $rel = Retry { Invoke-RestMethod -Method Post -Headers $h -Uri "$api/releases" -ContentType 'application/json; charset=utf-8' `
        -Body ([Text.Encoding]::UTF8.GetBytes($body)) }
    foreach ($path in @($zip,(Join-Path $work 'TahoeShell-update.json'))) {
        $item = Get-Item -LiteralPath $path
        $mime = if ($item.Extension -eq '.zip') {'application/zip'} else {'application/json'}
        $digest = 'sha256:' + (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
        $up = "https://uploads.github.com/repos/$repo/releases/$($rel.id)/assets?name=$($item.Name)"
        Retry {
            $now = Invoke-RestMethod -Headers $h "$api/releases/$($rel.id)"
            if (!$now.draft) {throw 'Expected draft release'}
            foreach ($a in @($now.assets | Where-Object { $_.name -eq $item.Name })) {
                Invoke-RestMethod -Method Delete -Headers $h "$api/releases/assets/$($a.id)" | Out-Null
            }
            $asset = Invoke-RestMethod -Method Post -Headers $h -Uri $up -ContentType $mime -InFile $path
            if ($asset.state -ne 'uploaded' -or $asset.name -cne $item.Name -or
                $asset.size -ne $item.Length -or $asset.digest -ine $digest) {throw 'Upload verification failed'}
        }
    }
    $publish = [Text.Encoding]::UTF8.GetBytes((@{ draft = $false } | ConvertTo-Json))
    $rel = Retry { Invoke-RestMethod -Method Patch -Headers $h -Uri "$api/releases/$($rel.id)" -ContentType 'application/json; charset=utf-8' -Body $publish }
    Write-Host ("Выпуск {0} готов: {1:N1} МБ, {2}" -f $tag, ((Get-Item $zip).Length / 1MB), $rel.html_url)
} catch {
    Write-Host "ОШИБКА: $_"
    exit 1
} finally {
    $mutex.ReleaseMutex()
}
