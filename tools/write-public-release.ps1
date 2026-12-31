# Derive public metadata from the exact ZIP that will be attached to the release.
param([Parameter(Mandatory)][string]$Archive)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$file=Get-Item -LiteralPath $Archive
if (!$file.Length -or $file.Length -gt 128MB) {throw 'Invalid package size'}
$zip=[IO.Compression.ZipFile]::OpenRead($file.FullName)
try {
    $entries=@($zip.Entries | Where-Object FullName -ceq 'update.json')
    if ($entries.Count -ne 1 -or $entries[0].Length -gt 1MB) {throw 'Invalid package manifest'}
    $reader=[IO.StreamReader]::new($entries[0].Open())
    try {$m=$reader.ReadToEnd() | ConvertFrom-Json} finally {$reader.Dispose()}
} finally {$zip.Dispose()}
if ($m.repo -cne 'yuknotme/TahoeShell' -or $m.version -lt 282 -or $m.version -gt 65535 -or
    $m.tag -cne "v$([int]$m.version)" -or $m.commit -cnotmatch '^[0-9a-f]{40}$') {throw 'Invalid release'}
$json=[ordered]@{
    format=1
    repo=$m.repo
    tag=$m.tag
    commit=$m.commit
    channel='stable'
    file='TahoeShell-update.zip'
    size=$file.Length
    sha256=(Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
} | ConvertTo-Json -Compress
$path=Join-Path $file.DirectoryName 'TahoeShell-update.json'
[IO.File]::WriteAllText($path,$json,[Text.UTF8Encoding]::new($false))
