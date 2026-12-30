# Общее описание файлов для выпуска, переносной сборки и локальной проверки.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Directory,
    [Parameter(Mandatory)][string]$Repository,
    [Parameter(Mandatory)][int]$Version,
    [Parameter(Mandatory)][string]$Commit
)
$ErrorActionPreference = 'Stop'
$dir = (Get-Item -LiteralPath $Directory).FullName.TrimEnd('\')
if ($Version -lt 1 -or $Commit -notmatch '^[a-fA-F0-9]{40}$' -or $Repository -notmatch '^[\w.-]+/[\w.-]+$') { throw 'Недопустимая версия' }
if ((Get-Item -LiteralPath (Join-Path $dir 'TahoeShell.exe')).VersionInfo.FileBuildPart -ne $Version) { throw 'Неверная версия программы' }
$files = @('TahoeShell.exe','TahoeHook.dll','TahoeHook32.dll','TahoeHookHost.exe','TahoeHookHost32.exe',
           'update.ps1','Обновить TahoeShell.cmd')
$files += @(Get-ChildItem -LiteralPath (Join-Path $dir 'config') -Recurse -File -Force |
    ForEach-Object { $_.FullName.Substring($dir.Length+1).Replace('\','/') } | Sort-Object)
foreach ($item in 'config/theme.json','config/motion.json','config/lang/en.json','config/menus/default.json') {
    if ($files -notcontains $item) { throw "Нет файла $item" }
}
$records = @(foreach ($name in $files) {
    $f = Get-Item -LiteralPath (Join-Path $dir $name) -Force
    if ($f.Name -ieq 'user.json' -or $f.Length -le 0 -or $f.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Лишний или пустой файл $name" }
    [ordered]@{ path = $name; bytes = $f.Length; sha256 = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash }
})
$info = [ordered]@{ format = 2; repo = $Repository; version = $Version; tag = "v$Version"; commit = $Commit
    date = [DateTime]::UtcNow.ToString('o'); sha256 = $records[0].sha256; files = $records }
[IO.File]::WriteAllText((Join-Path $dir 'update.json'),($info | ConvertTo-Json -Depth 5),[Text.UTF8Encoding]::new($false))
