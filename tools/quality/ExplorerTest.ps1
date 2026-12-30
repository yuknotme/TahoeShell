# Explicit opt-in. Never close a previously open window or use user files.
param([Parameter(Mandatory)][string]$BinaryDirectory)
$ErrorActionPreference='Stop'
$bin=(Resolve-Path -LiteralPath $BinaryDirectory).Path
$exe=Join-Path $bin 'MotionQA.exe'
$cfg=(Resolve-Path -LiteralPath "$PSScriptRoot\..\..\config").Path
$dir=Join-Path $bin ('Explorer-test-'+[guid]::NewGuid().ToString('N'))
$null=[IO.Directory]::CreateDirectory($dir)
$path=Join-Path $dir 'Образец, 1.txt'
[IO.File]::WriteAllText($path,'Test file')
[IO.File]::WriteAllText((Join-Path $dir 'comparison.txt'),'Other row')
$shell=New-Object -ComObject Shell.Application
$existing=@{}
foreach ($w in $shell.Windows()) { $existing[[string]$w.HWND]=$true }
& $exe $cfg --explorer $path
if ($LASTEXITCODE) {throw "Spotlight returned $LASTEXITCODE"}
$ready=$false
$owned=$null
try {
    for ($attempt=0; $attempt -lt 40 -and !$ready; ++$attempt) {
        foreach ($w in $shell.Windows()) {
            if ($existing.ContainsKey([string]$w.HWND)) {continue}
            try {
                if ($w.Document.Folder.Self.Path -ine $dir) {continue}
                $owned=$w
                $items=$w.Document.SelectedItems()
                if ($items.Count -eq 1 -and $items.Item(0).Path -ieq $path) {$ready=$true;break}
            } catch {}
        }
        if (!$ready) {Start-Sleep -Milliseconds 150}
    }
    if (!$ready) {throw 'No separate Explorer fixture with the expected selected item'}
    Write-Host 'PASS Windows Explorer selected the exact Cyrillic filename with comma and space'
} finally {
    if ($owned -and !$existing.ContainsKey([string]$owned.HWND) -and $owned.Document.Folder.Self.Path -ieq $dir) {
        $id=$owned.HWND
        $owned.Quit()
        Start-Sleep -Milliseconds 400
        if (@($shell.Windows() | Where-Object {$_.HWND -eq $id -and $_.Document.Folder.Self.Path -ieq $dir}).Count) {
            throw 'Test Explorer window still open'
        }
        Write-Host 'Closed only the newly created test Explorer window'
    }
}
