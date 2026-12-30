# Run from an x64 VS 2022 Developer PowerShell. Output is written only below -Output.
param(
    [Parameter(Mandatory=$true)][string]$Output,
    [ValidateSet('Argus','Motion','Recorder','Stability','Camera','Banners','Bands','Index','Windows','All')][string]$Suite='All',
    [string]$Build,
    [string]$Baseline,
    [switch]$Hardware,
    [switch]$Dwm
)
$ErrorActionPreference='Stop'
$root=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$null=New-Item -Path $Output -ItemType Directory -Force
$out=(Resolve-Path -LiteralPath $Output).Path
if($Baseline){$Baseline=(Resolve-Path -LiteralPath $Baseline).Path}
if($Build){$Build=(Resolve-Path -LiteralPath $Build).Path}
$common='/nologo /O2 /EHsc /permissive- /utf-8 /std:c++20 /Zc:__cplusplus /Gy /bigobj /MT /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_WIN32_WINNT=0x0A00' -split ' '
$libs='ole32.lib oleaut32.lib advapi32.lib shell32.lib shlwapi.lib user32.lib gdi32.lib windowsapp.lib d3d11.lib dxgi.lib dxguid.lib d2d1.lib dwrite.lib dwmapi.lib d3dcompiler.lib' -split ' '
function Invoke-QualityBinary([string]$Name,[string[]]$Options=@()) {
    & "$out\$Name.exe" @Options
    if($LASTEXITCODE){ throw "$Name returned $LASTEXITCODE" }
}
function Build-QualityBinary([string]$Name,[string[]]$Sources,[string[]]$Options=@(),[string[]]$Extra=@()) {
    & cl.exe @common @Options "/I$root\src" "/I$root\res" @Sources "/Fe:$Name.exe" /link /OPT:REF @libs @Extra
    if($LASTEXITCODE){ throw "Compilation failed for $Name" }
}
Push-Location -LiteralPath $out
try {
    if($Suite -in 'All','Argus'){
        $stats=[IO.File]::ReadAllText("$root\src\platform\SystemStats.cpp")
        $pos=$stats.IndexOf('void SystemStats::start(', [StringComparison]::Ordinal)
        if($pos -lt 0){throw 'SystemStats entry point not found'}
        $worker=[IO.File]::ReadAllText("$PSScriptRoot\WorkerFakes.h") + [Environment]::NewLine + $stats.Substring($pos)
        [IO.File]::WriteAllText("$out\TestWorker.cpp",$worker,[Text.UTF8Encoding]::new($false))
        Build-QualityBinary ArgusTest @("$PSScriptRoot\ArgusTest.cpp","$root\src\platform\ArgusTemperature.cpp","$root\src\core\Json.cpp","$out\TestWorker.cpp") @('/DTAHOE_QA_ARGUS','/DTAHOE_QA_STATS','/W4','/wd4100') @('version.lib')
        Invoke-QualityBinary ArgusTest
    }
    if($Suite -in 'All','Index'){
        if($Baseline -and (Test-Path -LiteralPath "$Baseline\src\platform\FileIndex.cpp")){
            Build-QualityBinary Index280 @("$PSScriptRoot\IndexTest.cpp") @('/DTAHOE_QA_INDEX_BASE',"/I$Baseline\src")
            Invoke-QualityBinary Index280
        }
        Build-QualityBinary IndexTest @("$PSScriptRoot\IndexTest.cpp")
        Invoke-QualityBinary IndexTest
    }
    if($Suite -in 'All','Motion'){
        Build-QualityBinary MotionTest @("$PSScriptRoot\MotionTest.cpp")
        Invoke-QualityBinary MotionTest
    }
    if($Suite -in 'All','Recorder'){
    Build-QualityBinary RecorderTest @("$PSScriptRoot\RecorderTest.cpp","$root\src\core\Log.cpp")
    Invoke-QualityBinary RecorderTest
}
if($Suite -in 'All','Stability'){
        Build-QualityBinary StabilityTest @("$PSScriptRoot\StabilityTest.cpp")
        Invoke-QualityBinary StabilityTest
    }
    if($Suite -in 'All','Banners'){
        Build-QualityBinary BannerTest @("$PSScriptRoot\BannerTest.cpp","$root\src\core\Json.cpp")
        Invoke-QualityBinary BannerTest
    }
    if($Suite -in 'All','Camera'){
        Build-QualityBinary CameraTest @("$PSScriptRoot\CameraTest.cpp","$root\src\platform\CameraActivity.cpp") @() @('mfuuid.lib','mfplat.lib')
        Invoke-QualityBinary CameraTest
    }
    if($Suite -in 'All','Bands'){
        $tested=282
        if ($Build -and (Test-Path -LiteralPath "$Build\Release\TahoeShell.exe")) {
            $tested=[int](Get-Item -LiteralPath "$Build\Release\TahoeShell.exe").VersionInfo.FileBuildPart
            if($tested -lt 282){throw "Expected the current release build, got $tested"}
        }
        foreach($version in 280,$tested){
            $project=if($version -eq 280){$Baseline}else{$root}
            if(!$project){continue}
            foreach($required in 'src\render\GlassRenderer.cpp','shaders\glass.hlsl'){
                if(!(Test-Path -LiteralPath "$project\$required")){throw "Missing $version file $required"}
            }
            Build-QualityBinary "Band$version" @("$PSScriptRoot\BandTest.cpp","$project\src\render\GlassRenderer.cpp","$root\src\core\Log.cpp","$root\src\core\Paths.cpp") @("/DVERSION=$version","/I$project\src")
            Invoke-QualityBinary "Band$version" @('warp',"$project\shaders")
            if($Hardware){Invoke-QualityBinary "Band$version" @('hardware',"$project\shaders")}
        }
    }
    if($Suite -eq 'Windows' -or ($Suite -eq 'All' -and $Build)){
        if(!$Build){throw 'Pass -Build with the CMake build directory for x64 Release'}
        & "$PSScriptRoot\BuildLive.ps1" -Build $Build -Output $out
        $options=@("$root\config")
        if($Dwm){$options+='--dwm'}
        Invoke-QualityBinary MotionQA $options
    }
} finally {
    Pop-Location
}
