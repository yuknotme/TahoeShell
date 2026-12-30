# Запуск из Developer PowerShell x64, после обычной Release-сборки VS2022.
param([Parameter(Mandatory=$true)][string]$Build, [Parameter(Mandatory=$true)][string]$Output)
$ErrorActionPreference="Stop"
$root=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$buildPath=(Resolve-Path -LiteralPath $Build).Path
$objects=Join-Path $buildPath 'TahoeShell.dir\Release'
if (!(Test-Path -LiteralPath "$objects\app.res")) { throw 'Build TahoeShell for x64 Release first' }
$null=New-Item -Path $Output -ItemType Directory -Force
$out=(Resolve-Path -LiteralPath $Output).Path
$source=Get-Content -LiteralPath "$root\CMakeLists.txt" -Raw -Encoding UTF8
$libs=([regex]::Match($source,'target_link_libraries\(TahoeShell PRIVATE\s+([^\)]+)\)').Groups[1].Value -split '\s+') |
    Where-Object {$_} | ForEach-Object {"$_.lib"}
if($libs.Count -lt 24){throw 'Libraries not found'}
$paths=Get-ChildItem -LiteralPath $objects -Filter '*.obj' |
    Where-Object { $_.BaseName -ne 'main' -and $_.BaseName -ne 'Paths' } |
    ForEach-Object { '"'+$_.FullName+'"' }
if($paths.Count -lt 90){throw 'Not enough objects'}
# У теста своя функция appDataDir. Исходные файлы программы не переписываются.
$params=@('/nologo','/O2','/MT','/EHsc','/std:c++20','/bigobj','/permissive-','/utf-8','/Zc:__cplusplus','/Gy','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/D_WIN32_WINNT=0x0A00',"/I$root\src","/I$root\res","/I$root\hook","/I$root\shaders","/I$buildPath\generated")
Push-Location -LiteralPath $out
try {
    & cl.exe @params /c /DappDataDir=unusedSystemProfile "$root\src\core\Paths.cpp" /FoPathsLocal.obj
    if ($LASTEXITCODE) { throw 'Paths.cpp' }
    & cl.exe @params /c "$PSScriptRoot\WindowLiveTest.cpp" /FoWindowLiveTest.obj
    if ($LASTEXITCODE) { throw 'WindowLiveTest.cpp' }
    $linkArgs=@('/NOLOGO','/SUBSYSTEM:CONSOLE','/OPT:REF','/OPT:ICF','/OUT:MotionQA.exe','PathsLocal.obj','WindowLiveTest.obj',('"' + $objects + '\app.res"')) + $paths + $libs + @('user32.lib','gdi32.lib','advapi32.lib','uuid.lib','shell32.lib')
    [IO.File]::WriteAllLines("$out\live.rsp",[string[]]$linkArgs,[Text.Encoding]::Unicode)
    & link.exe '@live.rsp'
    if ($LASTEXITCODE) { throw 'WindowLiveTest link' }
} finally {Pop-Location}
