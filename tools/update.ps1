# Обновление из последнего стабильного выпуска или из локального архива.
# Windows PowerShell 5.1 / PowerShell 7. Без установки программ и без остановки по имени.
[CmdletBinding()]
param([string]$Target,[string]$Package,[switch]$CheckOnly,[switch]$Quiet)
$ErrorActionPreference='Stop'
$Here=[IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\')
$Required=@('TahoeShell.exe','TahoeHook.dll','TahoeHook32.dll','TahoeHookHost.exe','TahoeHookHost32.exe',
    'update.ps1','Обновить TahoeShell.cmd','config/theme.json','config/motion.json','config/lang/en.json','config/menus/default.json')
$RootNames=@($Required[0..6]) + 'update.json'

function Get-TahoeVersion([string]$Directory) {
    $exe=[IO.Path]::Combine($Directory,'TahoeShell.exe')
    if (![IO.File]::Exists($exe)) {return 0}
    return [int][Diagnostics.FileVersionInfo]::GetVersionInfo($exe).FileBuildPart
}
function Get-TahoeHash([string]$Path) {
    $s=[IO.File]::OpenRead($Path)
    $hash=[Security.Cryptography.SHA256]::Create()
    try {return [BitConverter]::ToString($hash.ComputeHash($s)).Replace('-','')}
    finally {$hash.Dispose();$s.Dispose()}
}
function Read-TahoeJson([string]$Path) {
    if (![IO.File]::Exists($Path) -or [IO.FileInfo]::new($Path).Length -gt 1MB) {throw 'Нет корректного описания обновления'}
    return ([IO.File]::ReadAllText($Path,[Text.UTF8Encoding]::new($false,$true)) | ConvertFrom-Json)
}
function Test-TahoeName([string]$Name) {
    if ($Name.Length -gt 180 -or $Name -match '[\x00-\x1f]' -or $Name -match '(^|/)(con|prn|aux|nul|com[0-9]|lpt[0-9]|user)(\.|/|$)') { return $false }
    return ($RootNames -contains $Name -or $Name -cmatch '^config/(?:(?:lang|menus)/)?[a-zA-Z0-9_-]+\.(json|icc)$' -or $Name -ceq 'config/mac/export-app-icons.js')
}
function Assert-TahoePlain([string]$Path) {
    try {
        $a=[IO.File]::GetAttributes($Path)
        if ($a -band [IO.FileAttributes]::ReparsePoint) {throw "Ссылка в пути. Обновление отменено. $Path"}
    } catch [IO.FileNotFoundException] {} catch [IO.DirectoryNotFoundException] {}
}
function Get-TahoeFile([string]$Directory,[string]$Name) {
    if (!(Test-TahoeName $Name)) { throw "Недопустимый файл в пакете. $Name" }
    $p=[IO.Path]::GetFullPath($Directory).TrimEnd('\')
    Assert-TahoePlain $p
    foreach ($piece in $Name.Split('/')) {
        $p=[IO.Path]::Combine($p,$piece)
        Assert-TahoePlain $p
    }
    if ([IO.Directory]::Exists($p)) {throw "Папка вместо файла. $Name"}
    return $p
}
function New-TahoeDirectory([string]$Parent,[string]$Prefix) {
    $dir=[IO.Path]::Combine([IO.Path]::GetFullPath($Parent),$Prefix+[Guid]::NewGuid().ToString('N'))
    if ([IO.Directory]::Exists($dir)) {throw 'Служебная папка уже существует'}
    $null=[IO.Directory]::CreateDirectory($dir)
    Assert-TahoePlain $dir
    return $dir
}
function Remove-TahoeTemporary([string]$Parent,[string]$Path) {
    $root=[IO.Path]::GetFullPath($Parent).TrimEnd('\')
    $full=[IO.Path]::GetFullPath($Path).TrimEnd('\')
    if ([IO.Path]::GetDirectoryName($full) -ine $root -or
        [IO.Path]::GetFileName($full) -cnotmatch '^\.Tahoe(Swap|Download)-[a-f0-9]{32}$') {throw 'Некорректная временная папка'}
    if (![IO.Directory]::Exists($full)) {return}
    Assert-TahoePlain $full
    # Собственная временная папка. Не переходить по ссылкам и не удалять другие файлы установки.
    $dirs=[Collections.Generic.List[string]]::new()
    $dirs.Add($full)
    for ($i=0; $i -lt $dirs.Count; ++$i) {
        foreach ($pathItem in [IO.Directory]::GetFileSystemEntries($dirs[$i])) {
            Assert-TahoePlain $pathItem
            if ([IO.Directory]::Exists($pathItem)) {$dirs.Add($pathItem)}
        }
    }
    [IO.Directory]::Delete($full,$true)
}
function Expand-TahoePackage([string]$Archive,[string]$Output) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    if ([IO.FileInfo]::new($Archive).Length -gt 128MB) {throw 'Слишком большой архив'}
    $zip=[IO.Compression.ZipFile]::OpenRead($Archive)
    $names=@{}
    $sum=0L
    try {
        if ($zip.Entries.Count -gt 512) {throw 'Лишние элементы архива'}
        foreach ($e in $zip.Entries) {
            $name=$e.FullName.Replace('\','/')
            if ($names.ContainsKey($name)) {throw "Повтор файла в архиве. $name"}
            $names[$name]=$true
            if ($name -cin @('config/','config/lang/','config/menus/','config/mac/') -and $e.Length -eq 0) {continue}
            $sum+=$e.Length
            if ($e.Length -le 0 -or $e.Length -gt 64MB -or $sum -gt 256MB) {throw 'Недопустимый размер пакета'}
            $path=Get-TahoeFile $Output $name
            $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
            $inputStream=$e.Open()
            try {
                $dst=[IO.File]::Open($path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
                try {
                    $buffer=[byte[]]::new(65536)
                    while (($n=$inputStream.Read($buffer,0,$buffer.Length)) -gt 0) {
                        if ($dst.Length+$n -gt $e.Length) {throw 'Неверная длина файла в ZIP'}
                        $dst.Write($buffer,0,$n)
                    }
                    if ($dst.Length -ne $e.Length) {throw 'Оборванный архив'}
                } finally {$dst.Dispose()}
            } finally {$inputStream.Dispose()}
        }
    } finally {$zip.Dispose()}
}
function Test-TahoePayload([string]$Directory,[int]$Expected,[string]$Repo,[switch]$Strict) {
    $meta=Get-TahoeFile $Directory 'update.json'
    $m=Read-TahoeJson $meta
    if ($m.format -ne 2 -or $m.version -lt 282 -or $m.version -gt 65535 -or $m.tag -cne "v$($m.version)" -or
        ($Expected -and [int]$m.version -ne $Expected) -or ($Repo -and $Repo -ine $m.repo) -or
        $m.repo -notmatch '^[\w.-]+/[\w.-]+$' -or $m.commit -notmatch '^[0-9a-f]{40}$' -or
        $m.files.Count -lt $Required.Count -or $m.files.Count -gt 500) {throw 'Неверное описание выпуска'}
    $seen=@{'update.json'=$true}
    foreach ($r in $m.files) {
        $name=[string]$r.path
        if ($seen.ContainsKey($name) -or $r.sha256 -notmatch '^[A-F0-9]{64}$' -or [long]$r.bytes -lt 1 -or [long]$r.bytes -gt 64MB) {throw "Ошибка в списке файлов. $name"}
        $seen[$name]=$true
        $f=Get-TahoeFile $Directory $name
        if (![IO.File]::Exists($f) -or [IO.FileInfo]::new($f).Length -ne [long]$r.bytes -or (Get-TahoeHash $f) -ine $r.sha256) {throw "Не прошла проверка файла. $name"}
        if ($name -ieq 'TahoeShell.exe' -and $m.sha256 -ine $r.sha256) {throw 'Не совпал отпечаток программы'}
    }
    foreach ($name in $Required) { if (!$seen.ContainsKey($name)) {throw "Пропущен файл. $name"} }
    if ($Strict -and [IO.Directory]::GetFiles($Directory,'*',[IO.SearchOption]::AllDirectories).Count -ne $seen.Count) {throw 'В архиве есть файлы вне списка'}
    if ((Get-TahoeVersion $Directory) -ne $m.version) {throw 'Версия в программе отличается от версии пакета'}
    return $m
}
function Get-TahoeRunning([string]$Directory) {
    $wanted=[IO.Path]::Combine($Directory,'TahoeShell.exe')
    Get-Process -Name TahoeShell -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -and [IO.Path]::GetFullPath($_.Path) -ieq $wanted
    }
}
function Find-TahoeDirectory {
    if ([IO.Directory]::Exists((Join-Path $Here 'fonts')) -or [IO.Directory]::Exists((Join-Path $Here 'AppleIcons'))) {return $Here}
    $active=@(Get-Process -Name TahoeShell -ErrorAction SilentlyContinue | Where-Object {$_.Path} |
        ForEach-Object { [IO.Path]::GetDirectoryName($_.Path) } | Sort-Object -Unique)
    if ($active.Count -gt 1) {throw 'Запущено несколько установок. Укажите папку программы параметром -Target.'}
    if ($active.Count -eq 1) {return $active[0]}
    try {
        $task=[xml](& "$env:SystemRoot\System32\schtasks.exe" /query /tn TahoeShell /xml 2>$null | Out-String)
        $command=([string]$task.Task.Actions.Exec.Command).Trim('"')
        if ([IO.Path]::GetFileName($command) -ieq 'TahoeShell.exe' -and [IO.File]::Exists($command)) {return [IO.Path]::GetDirectoryName($command)}
    } catch {}
    return $Here
}
function Request-TahoeExit([string]$Directory,[int]$Version) {
    $running=@(Get-TahoeRunning $Directory)
    if (!$running.Count) {return $false}
    if (!('TahoeUpdateWindows' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class TahoeUpdateWindows {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string name, string title);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern uint RegisterWindowMessage(string name);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr hwnd,uint msg,IntPtr wp,IntPtr lp,uint flags,uint ms,out UIntPtr result);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd,uint msg,IntPtr wp,IntPtr lp);
    public static IntPtr Find(string cls,int pid) {
        IntPtr hwnd=IntPtr.Zero;
        while ((hwnd=FindWindowEx(IntPtr.Zero,hwnd,cls,null))!=IntPtr.Zero) {
            uint owner;
            if(GetWindowThreadProcessId(hwnd,out owner)!=0 && owner==pid) return hwnd;
        }
        return IntPtr.Zero;
    }
    public static bool Close(IntPtr hwnd,int pid,bool supported) {
        uint owner;
        if (GetWindowThreadProcessId(hwnd,out owner)==0 || owner!=pid) return false;
        if (!supported) return PostMessage(hwnd,0x10,IntPtr.Zero,IntPtr.Zero);
        var msg=RegisterWindowMessage("TahoeShell.SafeUpdate.v1");
        UIntPtr result;
        return msg!=0 && SendMessageTimeout(hwnd,msg,new IntPtr(0x54483282),IntPtr.Zero,0x23,1500,out result)!=IntPtr.Zero && result.ToUInt64()==1;
    }
}
'@
    }
    $shell=$null
    foreach ($p in $running) {
        foreach ($cls in 'TahoeShell.SettingsApp','TahoeShell.Setup','TahoeShell.FinderApp') {
            if ([TahoeUpdateWindows]::Find($cls,$p.Id) -ne [IntPtr]::Zero) { throw 'Закройте открытые окна TahoeShell и повторите обновление.' }
        }
        $w=[TahoeUpdateWindows]::Find('TahoeShell.App',$p.Id)
        if ($w -ne [IntPtr]::Zero) {
            if ($shell) {throw 'Несколько окон оболочки. Закройте их и повторите обновление.'}
            $shell=@{ window=$w; process=$p }
        }
    }
    if (!$shell) {throw 'Не найдено основное окно запущенной копии. Закройте TahoeShell и повторите попытку.'}
    if ($Version -lt 282) {
        if ($Quiet) {throw 'В этой версии нет проверки несохранённой работы. Закройте TahoeShell и повторите попытку.'}
        Write-Host 'Завершите запись экрана, сохраните снимки и черновики ответов в TahoeShell.'
        if ((Read-Host 'Закрыть эту копию TahoeShell для обновления? [д/н]') -notmatch '^(да|д|y|yes)$') {throw 'Обновление отменено'}
    }
    if ($shell.process.HasExited -or ![TahoeUpdateWindows]::Close($shell.window,$shell.process.Id,($Version -ge 282))) {
        throw 'Приложение занято или содержит несохранённые изменения. Файлы не менялись.'
    }
    $timeout=[Diagnostics.Stopwatch]::StartNew()
    while ($timeout.Elapsed.TotalSeconds -lt 12) {
        if (!@(Get-TahoeRunning $Directory).Count) {return $true}
        Start-Sleep -Milliseconds 125
    }
    throw 'TahoeShell не закрылся. Обновление остановлено без принудительного завершения.'
}
function Start-TahoeAgain([string]$Directory) {
    if (@(Get-TahoeRunning $Directory).Count) {return}
    $exe=Get-TahoeFile $Directory 'TahoeShell.exe'
    Start-Process -FilePath $exe -WorkingDirectory $Directory -WindowStyle Hidden
}
function New-TahoeJournal([string]$Directory,[string]$Source,$Metadata,[string]$Stage) {
    $incoming=Join-Path $Stage 'new'
    $old=Join-Path $Stage 'old'
    $metaPath=Get-TahoeFile $Source 'update.json'
    $targets=@($Metadata.files | Where-Object { $_.path -ine 'TahoeShell.exe' }) +
        @($Metadata.files | Where-Object { $_.path -ieq 'TahoeShell.exe' }) +
        @([pscustomobject]@{path='update.json';sha256=(Get-TahoeHash $metaPath)})
    $changes=@(foreach ($entry in $targets) {
        $name=$entry.path
        $out=Get-TahoeFile $Directory $name
        $new=Get-TahoeFile $incoming $name
        $backup=Get-TahoeFile $old $name
        $file=Get-TahoeFile $Source $name
        $before=''
        if ([IO.File]::Exists($out)) {
            $before=Get-TahoeHash $out
            if ($before -ieq $entry.sha256) {continue}
            if ([IO.FileInfo]::new($out).Length -gt 128MB) {throw "Неожиданный размер заменяемого файла. $name"}
            $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($backup))
            [IO.File]::Copy($out,$backup)
            if ((Get-TahoeHash $backup) -ine $before) {throw "Не удалось сохранить копию. $name"}
        }
        $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($new))
        [IO.File]::Copy($file,$new)
        if ((Get-TahoeHash $new) -ine $entry.sha256) {throw "Файл изменился после проверки. $name"}
        [ordered]@{path=$name; before=$before; after=$entry.sha256}
    })
    return [ordered]@{ stage=[IO.Path]::GetFileName($Stage); version=$Metadata.version; changes=$changes }
}
function Set-TahoeFile([string]$Source,[string]$Destination,[string]$Name,[string]$Stage) {
    $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Destination))
    if (![IO.File]::Exists($Destination)) { [IO.File]::Move($Source,$Destination);return }
    $previous=[IO.Path]::Combine($Stage,[Guid]::NewGuid().ToString('N')+'.old')
    try { [IO.File]::Replace($Source,$Destination,$previous,$true) }
    catch {
        # Старые DLL могут оставаться загруженными. Разрешённое Windows
        # переименование обходит необходимость закрывать сторонние приложения.
        if ($Name -notin 'TahoeHook.dll','TahoeHook32.dll' -or [IO.File]::Exists($previous)) {throw}
        [IO.File]::Move($Destination,$previous)
        [IO.File]::Move($Source,$Destination)
    }
}
function Restore-TahoeJournal([string]$Directory,[string]$File) {
    Assert-TahoePlain $File
    $j=Read-TahoeJson $File
    if ($j.stage -cnotmatch '^\.TahoeSwap-[a-f0-9]{32}$' -or $j.changes.Count -gt 501) {throw 'Повреждён журнал восстановления'}
    $stage=Join-Path $Directory $j.stage
    Assert-TahoePlain $stage
    $backupRoot=Join-Path $stage 'old'
    $restore=@()
    $seen=@{}
    foreach ($c in $j.changes) {
        if ($seen.ContainsKey($c.path) -or $c.after -notmatch '^[a-f0-9]{64}$' -or ($c.before -and $c.before -notmatch '^[a-f0-9]{64}$')) {throw 'Повреждена запись восстановления'}
        $seen[$c.path]=$true
        $out=Get-TahoeFile $Directory $c.path
        $backup=Get-TahoeFile $backupRoot $c.path
        $cur=if ([IO.File]::Exists($out)) {Get-TahoeHash $out} else {''}
        if ($cur -ieq $c.before) {continue}
        if ($cur -and $cur -ine $c.after) { throw "Во время обновления файл изменён вручную. Сохранены обе копии. $out" }
        if ($c.before -and (Get-TahoeHash $backup) -ine $c.before) {throw "Отличается резервная копия. $($c.path)"}
        $restore+=$c
    }
    [array]::Reverse($restore)
    foreach ($c in $restore) {
        $out=Get-TahoeFile $Directory $c.path
        if (!$c.before) {
            if ((Get-TahoeHash $out) -ine $c.after) {throw 'Файл изменён во время отката'}
            [IO.File]::Delete($out)
        } else {
            $tmp=Join-Path $stage ([Guid]::NewGuid().ToString('N')+'.restore')
            [IO.File]::Copy((Get-TahoeFile $backupRoot $c.path),$tmp)
            Set-TahoeFile $tmp $out $c.path $stage
            if ((Get-TahoeHash $out) -ine $c.before) {throw "Ошибка восстановления. $($c.path)"}
        }
    }
    [IO.File]::Delete($File)
    try {Remove-TahoeTemporary $Directory $stage} catch {Write-Warning "Сохранена служебная папка $stage"}
}
function GitHubToken {
    $t = Join-Path $env:TEMP ("tahoe-cred-{0}.txt" -f [guid]::NewGuid())
    [IO.File]::WriteAllText($t, "protocol=https`nhost=github.com`n`n", (New-Object Text.UTF8Encoding $false))
    try { $out = cmd /c "git credential fill < `"$t`"" 2>$null } finally { Remove-Item $t -ErrorAction SilentlyContinue }
    return ($out | Where-Object { $_ -like 'password=*' } | Select-Object -First 1) -replace '^password=', ''
}
function Install-TahoePayload([string]$Directory,[string]$Source,$Metadata) {
    if (!$Directory -or ![IO.Directory]::Exists($Directory)) {throw 'Папка программы не найдена'}
    $dir=[IO.Path]::GetFullPath($Directory).TrimEnd('\')
    if ($dir -ieq $Source) {throw 'Распакуйте пакет отдельно от программы'}
    Assert-TahoePlain $dir
    $lock=Join-Path $dir '.TahoeShell-update.lock'
    $journal=Join-Path $dir '.TahoeShell-update.pending'
    Assert-TahoePlain $lock
    Assert-TahoePlain $journal
    $mutex=[IO.File]::Open($lock,[IO.FileMode]::OpenOrCreate,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
    $restart=$false
    $stage=''
    try {
        if ([IO.File]::Exists($journal)) {
            if (@(Get-TahoeRunning $dir).Count) {throw 'Закройте TahoeShell для восстановления прерванного обновления.'}
            Restore-TahoeJournal $dir $journal
            Write-Host 'Предыдущая версия восстановлена после прерывания.'
        }
        $current=Get-TahoeVersion $dir
        if (!$current) {throw "Не найдена версия установленного TahoeShell. $dir"}
        if ($current -ge $Metadata.version) {Write-Host "Установлена версия v$current. Замена не требуется.";return}
        Write-Host "Обновляю v$current до v$($Metadata.version) в папке $dir"
        $stage=New-TahoeDirectory $dir '.TahoeSwap-'
        $j=New-TahoeJournal $dir $Source $Metadata $stage
        $manifest=Join-Path $stage 'journal.tmp'
        $bytes=[Text.UTF8Encoding]::new($false).GetBytes(($j | ConvertTo-Json -Depth 5))
        $stream=[IO.File]::Open($manifest,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
        try {$stream.Write($bytes,0,$bytes.Length);$stream.Flush($true)} finally {$stream.Dispose()}
        $restart=Request-TahoeExit $dir $current
        if (@(Get-TahoeRunning $dir).Count) {throw 'Приложение запустилось во время обновления'}
        # Журнал публикуется до первой замены. Между томами файлы не перемещаются.
        [IO.File]::Move($manifest,$journal)
        try {
            foreach ($c in $j.changes) {
                $out=Get-TahoeFile $dir $c.path
                $next=Get-TahoeFile (Join-Path $stage 'new') $c.path
                $hash=if ([IO.File]::Exists($out)) { Get-TahoeHash $out } else {''}
                if ($hash -ine $c.before) {throw "Файл изменился во время подготовки. $($c.path)"}
                Set-TahoeFile $next $out $c.path $stage
            }
            $null=Test-TahoePayload $dir $Metadata.version $Metadata.repo
            [IO.File]::Delete($journal)
        } catch {
            $why=$_.Exception.Message
            try {Restore-TahoeJournal $dir $journal}
            catch {throw "Обновление прервано. Не запускайте программу. Повторите обновление для восстановления из $stage. $why. $_"}
            throw "Предыдущая версия восстановлена. $why"
        }
        Write-Host "Готово. Установлена версия v$($Metadata.version)."
    } finally {
        if (![IO.File]::Exists($journal) -and $stage) {
            try {Remove-TahoeTemporary $dir $stage} catch {Write-Warning "Сохранена служебная папка $stage"}
        }
        $mutex.Dispose()
        if ($restart -and ![IO.File]::Exists($journal)) { Start-TahoeAgain $dir }
    }
}
function Get-TahoeRelease([string]$Repository,[int]$Current,[string]$Cache) {
    if ($Repository -notmatch '^[a-z0-9_.-]+/[a-z0-9_.-]+$' -or $Repository -match '\.\.') {throw 'Неверное имя репозитория'}
    [Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12
    $url="https://api.github.com/repos/$Repository/releases"
    $h=@{Accept='application/vnd.github+json';'User-Agent'='TahoeShell-update'}
    try {$r=Invoke-RestMethod -Uri "$url/latest" -Headers $h -TimeoutSec 20}
    catch {
        if ([int]$_.Exception.Response.StatusCode -notin 401,404 -or !(Get-Command git.exe -ErrorAction SilentlyContinue)) {throw}
        $token=GitHubToken
        if (!$token) {throw 'Для закрытого репозитория требуется вход в GitHub'}
        $h.Authorization="Bearer $token"
        $r=Invoke-RestMethod -Uri "$url/latest" -Headers $h -TimeoutSec 20
    }
    if ($r.prerelease -or $r.draft -or $r.tag_name -cnotmatch '^v([0-9]{1,5})$') {throw 'Нет стабильного выпуска'}
    $latest=[int]$Matches[1]
    if ($latest -le $Current) {Write-Host "Установлена версия v$Current. Обновление не требуется.";return}
    $assets=@($r.assets | Where-Object {$_.name -ceq 'TahoeShell-update.zip'})
    if ($assets.Count -ne 1 -or !$assets[0].size -or $assets[0].size -gt 128MB -or $assets[0].digest -notmatch '^sha256:([0-9A-F]{64})$') {
        throw 'Нет проверяемого архива выпуска'
    }
    $digest=$Matches[1]
    $asset=$assets[0]
    $archive=Join-Path $Cache 'payload.zip'
    $request=[Net.HttpWebRequest]::Create("$url/assets/$([long]$asset.id)")
    $request.UserAgent=$h.'User-Agent'
    $request.Accept='application/octet-stream'
    $request.AllowAutoRedirect=$false
    $request.Timeout=30000
    $request.ReadWriteTimeout=30000
    if ($h.Authorization) {$request.Headers.Add('Authorization',$h.Authorization)}
    $response=$request.GetResponse()
    try {
        if ($response.Headers['Location']) {
            $uri=[Uri]$response.Headers['Location']
            if ($uri.Scheme -ne 'https') {throw 'Неожиданный адрес архива'}
            $response.Dispose()
            $request=[Net.HttpWebRequest]::Create($uri)
            $request.UserAgent=$h.'User-Agent'
            $request.Timeout=30000
            $request.ReadWriteTimeout=30000
            $request.AllowAutoRedirect=$false
            $response=$request.GetResponse()
        }
        if ([int]$response.StatusCode -ne 200) {throw 'Архив временно недоступен'}
        $file=[IO.File]::Create($archive)
        try {
            $data=$response.GetResponseStream()
            $buffer=[byte[]]::new(65536)
            while (($length=$data.Read($buffer,0,$buffer.Length)) -gt 0) {
                if ($file.Length+$length -gt $asset.size) {throw 'Неверный размер загрузки'}
                $file.Write($buffer,0,$length)
            }
            if ($file.Length -ne $asset.size) {throw 'Загрузка прервалась'}
        } finally {$file.Dispose()}
    } finally {$response.Dispose()}
    if ((Get-TahoeHash $archive) -ine $digest) {throw 'Архив отличается от опубликованного'}
    return @{archive=$archive;version=$latest}
}
function Invoke-TahoeUpdate {
    $temp=[IO.Path]::GetTempPath()
    $cache=New-TahoeDirectory $temp '.TahoeDownload-'
    try {
        $dir=if ($Target) {[IO.Path]::GetFullPath($Target).TrimEnd('\')} elseif (!$CheckOnly) {Find-TahoeDirectory} else {''}
        $direct=$false
        $expected=0
        $repo=''
        if ($Package) {
            $archive=(Get-Item -LiteralPath $Package).FullName
        } elseif ($CheckOnly -or ($dir -ine $Here -and (Get-TahoeVersion $Here) -ge 282)) {
            $direct=$true
            $source=$Here
        } else {
            $info=Read-TahoeJson (Get-TahoeFile $Here 'update.json')
            $repo=$info.repo
            $current=Get-TahoeVersion $dir
            if ([IO.File]::Exists((Join-Path $dir '.TahoeShell-update.pending'))) {$current=0}
            $download=Get-TahoeRelease $repo $current $cache
            if (!$download) {return}
            $archive=$download.archive
            $expected=$download.version
        }
        if (!$direct) {
            $source=Join-Path $cache 'unpacked'
            Expand-TahoePackage $archive $source
        }
        $meta=Test-TahoePayload $source $expected $repo -Strict:(!$direct)
        Write-Host "Проверен пакет v$($meta.version), файлов $($meta.files.Count + 1)."
        if (!$CheckOnly) {Install-TahoePayload $dir $source $meta}
    } finally {
        try {Remove-TahoeTemporary $temp $cache} catch {Write-Warning "Не удалось убрать временную папку $cache"}
    }
}

if ($MyInvocation.InvocationName -ne '.') {
    $result=0
    try {Invoke-TahoeUpdate} catch {Write-Host "Ошибка. $($_.Exception.Message)" -ForegroundColor Red; $result=1}
    if (!$Quiet) {$null=Read-Host 'Нажмите Enter, чтобы закрыть'}
    exit $result
}
