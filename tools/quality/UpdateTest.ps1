# Windows PowerShell 5.1 and PowerShell 7. Only local disposable fixture directories.
param([Parameter(Mandatory)][string]$Build,[Parameter(Mandatory)][string]$OldPackage,[Parameter(Mandatory)][string]$Work)
$ErrorActionPreference='Stop'
$proj=(Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$bin=(Resolve-Path -LiteralPath "$Build\Release").Path
$old=(Resolve-Path -LiteralPath $OldPackage).Path
$workRoot=[IO.Path]::GetFullPath($Work)
$labDir=Join-Path $workRoot ('update-test-'+[guid]::NewGuid().ToString('N'))
$null=[IO.Directory]::CreateDirectory($labDir)
$env:TEMP=$labDir
$env:TMP=$labDir
$checks=0
function Assert-Update([bool]$Ok,[string]$Description) {
    if (!$Ok) {throw "FAIL $Description"}
    $script:checks++
}
function Assert-Reject([scriptblock]$Action,[string]$Description,[string]$Match='.') {
    $why=$null
    try {& $Action | Out-Null} catch { $why=$_.Exception.Message }
    Assert-Update ($why -and $why -match $Match) "$Description ($why)"
}
function Get-TreeHash([string]$Directory) {
    return (@(Get-ChildItem -LiteralPath $Directory -Recurse -Force -File |
        Where-Object {$_.Name -ne '.TahoeShell-update.lock'} | Sort-Object FullName |
        ForEach-Object { $_.FullName.Substring($Directory.Length)+':'+(Get-TahoeHash $_.FullName) }) -join ';')
}
function Add-ZipEntry([string]$Archive,[string]$Name,[string]$Contents='bad') {
    $zip=[IO.Compression.ZipFile]::Open($Archive,[IO.Compression.ZipArchiveMode]::Update)
    try {
        $s=$zip.CreateEntry($Name).Open()
        try {$bytes=[Text.Encoding]::UTF8.GetBytes($Contents);$s.Write($bytes,0,$bytes.Length)} finally {$s.Dispose()}
    } finally {$zip.Dispose()}
}
$dist=Join-Path $labDir 'Сборка, тест [1]'
$null=[IO.Directory]::CreateDirectory($dist)
foreach ($file in 'TahoeShell.exe','TahoeHook.dll','TahoeHook32.dll','TahoeHookHost.exe','TahoeHookHost32.exe') {
    [IO.File]::Copy((Join-Path $bin $file),(Join-Path $dist $file))
}
foreach ($file in 'update.ps1','Обновить TahoeShell.cmd') {
    [IO.File]::Copy((Join-Path "$proj\tools" $file),(Join-Path $dist $file))
}
Copy-Item -LiteralPath (Join-Path $proj 'config') -Destination (Join-Path $dist 'config') -Recurse
$expected=[int](Get-Item -LiteralPath (Join-Path $dist 'TahoeShell.exe')).VersionInfo.FileBuildPart
& "$proj\tools\write-update-manifest.ps1" -Directory $dist -Repository 'yuknotme/TahoeShell' -Version $expected -Commit ('0'*40)
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression
$good=Join-Path $labDir 'real.zip'
[IO.Compression.ZipFile]::CreateFromDirectory($dist,$good)
$install=Join-Path $labDir 'Тест [2]'
[IO.Compression.ZipFile]::ExtractToDirectory($old,$install)
$updated=Join-Path $dist 'update.ps1'
. $updated -Target $install -Package $good -Quiet
# Do not discover, stop or start any real processes.
function Get-TahoeRunning([string]$Directory) {
    if ($Directory -ine $install) {throw 'Target escaped QA directory'}
}
function Start-TahoeAgain([string]$Directory) {throw 'No process may be started'}
function Get-TahoeRelease {throw 'Network access is forbidden for these tests'}
Assert-Update ((Get-TahoeVersion $install) -lt $expected) 'baseline executable'
$initial=Get-TreeHash $install
$CheckOnly=$true
Invoke-TahoeUpdate
Assert-Update ((Get-TreeHash $install) -eq $initial) 'check-only does not touch install'
$CheckOnly=$false
$valid=Test-TahoePayload $dist $expected 'yuknotme/TahoeShell' -Strict
Assert-Reject {Test-TahoePayload $dist ($expected+1) 'yuknotme/TahoeShell'} 'wrong version'
Assert-Reject {Test-TahoePayload $dist $expected 'wrong/repo'} 'wrong repository'
foreach ($name in '../escape','config/../../outside','C:\x','config/foo:stream','config/COM1.json','config/user.json','config/../files',
    'config/PRN.icc','fonts/foo.ttf','AppleIcons/name.png','config/xxx.exe','config/theme.json.','config/.secret','config//test.json','config/BAD.json ') {
    Assert-Reject {Get-TahoeFile $install $name} "reject $name"
}
foreach ($entry in '../escape','config/../x','TahoeShell.exe','TAHOEShell.exe','config\THEME.json','config/unlisted.json','unrecognized.exe') {
    $bad=Join-Path $labDir ('bad-'+[guid]::NewGuid().ToString('N')+'.zip')
    [IO.File]::Copy($good,$bad)
    Add-ZipEntry $bad $entry
    $Package=$bad
    Assert-Reject { Invoke-TahoeUpdate } "damaged archive $entry"
    [IO.File]::Delete($bad)
    Assert-Update ((Get-TreeHash $install) -eq $initial) 'rejection before installation'
}
$Package=$good
foreach ($r in $valid.files) {
    $p=Get-TahoeFile $dist $r.path
    $s=[IO.File]::Open($p,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite)
    try {$v=$s.ReadByte();$s.Position=0;$s.WriteByte(($v -bxor 1))} finally {$s.Dispose()}
    Assert-Reject {Test-TahoePayload $dist $expected $valid.repo} "tamper $($r.path)" 'проверка файла'
    $s=[IO.File]::OpenWrite($p);try {$s.WriteByte($v)} finally {$s.Dispose()}
}
$manifest=Join-Path $dist 'update.json'
$raw=[IO.File]::ReadAllBytes($manifest)
foreach ($case in 'missing','duplicate','unsafe','version','hook') {
    $m=Read-TahoeJson $manifest
    switch ($case) {
        'missing' {[IO.File]::Delete($manifest)}
        'duplicate' {$m.files+=$m.files[0]}
        'unsafe' {$m.files[1].path='../../abc'}
        'version' {$m.version++;$m.tag="v$($m.version)"}
        'hook' {$m.files=@($m.files|Where-Object {$_.path -ne 'TahoeHook32.dll'})}
    }
    if ($case -ne 'missing') {[IO.File]::WriteAllText($manifest,($m|ConvertTo-Json -Depth 5))}
    Assert-Reject {Test-TahoePayload $dist 0 $valid.repo} "manifest $case"
    [IO.File]::WriteAllBytes($manifest,$raw)
}
$probe=Join-Path $install 'TahoeShell.exe'
$hold=[IO.File]::Open($probe,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
try {Assert-Reject {Invoke-TahoeUpdate} 'locked final executable triggers rollback' 'восстановлена'} finally {$hold.Dispose()}
Assert-Update ((Get-TreeHash $install) -eq $initial) 'all original files after failed replace'
$lockPath=Join-Path $install '.TahoeShell-update.lock'
$hold=[IO.File]::Open($lockPath,[IO.FileMode]::OpenOrCreate,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
try {Assert-Reject {Invoke-TahoeUpdate} 'simultaneous update'} finally {$hold.Dispose()}
Assert-Update ((Get-TreeHash $install) -eq $initial) 'concurrency lock'
foreach ($extra in 'custom.txt','config\extra.json','fonts\mine.ttf','AppleIcons\mine.png','user.json') {
    $path=Join-Path $install $extra
    $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
    [IO.File]::WriteAllText($path,$extra)
}
$prior=Get-TreeHash $install
foreach ($count in 1,4,100) {
    $stage=New-TahoeDirectory $install '.TahoeSwap-'
    $j=New-TahoeJournal $install $dist $valid $stage
    $journal=Join-Path $install '.TahoeShell-update.pending'
    [IO.File]::WriteAllText($journal,($j|ConvertTo-Json -Depth 5))
    foreach ($change in ($j.changes|Select-Object -First $count)) {
        Set-TahoeFile (Get-TahoeFile (Join-Path $stage 'new') $change.path) (Get-TahoeFile $install $change.path) $change.path $stage
    }
    Assert-Update ((Get-TreeHash $install) -ne $prior) "partial changes $count"
    Restore-TahoeJournal $install $journal
    Assert-Update ((Get-TreeHash $install) -eq $prior) "crash after $count operations"
}
Invoke-TahoeUpdate
Assert-Update ((Get-TahoeVersion $install) -eq $expected) 'installed version'
$null=Test-TahoePayload $install $expected $valid.repo
foreach ($extra in 'custom.txt','config\extra.json','fonts\mine.ttf','AppleIcons\mine.png','user.json') {
    Assert-Update ([IO.File]::ReadAllText((Join-Path $install $extra)) -ceq $extra) "preserve $extra"
}
$end=Get-TreeHash $install
Invoke-TahoeUpdate
Assert-Update ((Get-TreeHash $install) -eq $end) 'idempotent'
Assert-Update (@(Get-ChildItem -LiteralPath $labDir -Force | Where-Object Name -Like '.TahoeDownload-*').Count -eq 0) 'download cleanup'
Assert-Update (@(Get-ChildItem -LiteralPath $install -Force | Where-Object Name -Like '.TahoeSwap-*').Count -eq 0) 'swap cleanup'
Write-Host "PASS $checks updater checks on $($PSVersionTable.PSVersion) in $labDir"
