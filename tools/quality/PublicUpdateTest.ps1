# Network-free regression tests for the public client on Windows PowerShell 5.1 and PowerShell 7.
$client=Join-Path $PSScriptRoot '..\update.ps1'
. $client -Quiet
if ([IO.File]::ReadAllText($client) -match '(?i)\bgit(\.exe)?\b|credential fill|authorization|bearer |githubtoken|gcm_interactive') {throw 'Unexpected Git or login dependency'}
$repoName='yuknotme/TahoeShell'
$baseUrl="https://github.com/$repoName/releases"
$zipUrl="$baseUrl/download/v291/TahoeShell-update.zip"
$sha='BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD'
$script:checks=0
function Open-TahoeResponse([Uri]$Address) {
    $script:calls.Add($Address.AbsoluteUri)
    $body=''; $status=200; $loc=''
    switch ($Address.AbsoluteUri) {
        "$baseUrl/latest/download/TahoeShell-update.json" {
            $status=$script:first
            $loc=$script:nextUrl
        }
        "$baseUrl/download/v291/TahoeShell-update.json" {
            $status=302
            $loc='https://release-assets.githubusercontent.com/example?x=1'
        }
        'https://release-assets.githubusercontent.com/example?x=1' {$body=$script:json}
        "https://api.github.com/repos/$repoName/releases/latest" {$status=$script:apiCode; $body=$script:apiBody}
        $zipUrl {$body=$script:payload}
        default {throw "Unexpected request $Address"}
    }
    $bytes=[Text.Encoding]::UTF8.GetBytes($body)
    $response=[pscustomobject]@{Headers=@{Location=$loc};ContentLength=$bytes.Length;StatusCode=$status;Bytes=$bytes}
    $response | Add-Member ScriptMethod GetResponseStream {return [IO.MemoryStream]::new($this.Bytes)}
    $response | Add-Member ScriptMethod Dispose {$script:closed++}
    return $response
}
function Reset-Fixture {
    $script:first=302
    $script:nextUrl="$baseUrl/download/v291/TahoeShell-update.json"
    $script:payload='abc'
    $script:description=@{format=1;repo=$repoName;tag='v291';commit=('a'*40);channel='stable';file='TahoeShell-update.zip';size=3;sha256=$sha}
    $script:apiCode=200
    $script:asset=@{name='TahoeShell-update.zip';state='uploaded';size=3;digest="sha256:$sha";browser_download_url=$zipUrl}
    $script:rest=@{draft=$false;prerelease=$false;tag_name='v291';assets=@($script:asset)}
}
function Check([string]$Name,[string]$Expected,[int]$Requests,[int]$Installed=290) {
    $script:calls=[Collections.Generic.List[string]]::new()
    $script:closed=0
    $script:json=$script:description | ConvertTo-Json -Compress
    $script:apiBody=$script:rest | ConvertTo-Json -Depth 5 -Compress
    $tmp=[IO.Path]::GetTempPath()
    $folder=New-TahoeDirectory $tmp '.TahoeDownload-'
    try {
        $result=$null
        $outcome='skip'
        try {
            $result=Get-TahoeRelease $repoName $Installed $folder
            if ($result) {$outcome='download'}
        } catch {$outcome='reject'}
        if ($Expected -ne $outcome -or $Requests -ne $script:calls.Count -or $script:closed -ne $Requests) {
            throw "$Name expected $Expected ($Requests), got $outcome. Requests $script:calls, closed $script:closed"
        }
        if ($result -and ($result.version -ne 291 -or (Get-TahoeHash $result.archive) -ne $sha -or
            ($script:first -ne 404 -and $result.commit -ne ('a'*40)))) {throw 'Wrong package'}
        $script:checks++
    } finally {Remove-TahoeTemporary $tmp $folder}
}
Reset-Fixture
Check direct download 4
Check current skip 3 291
Check newer skip 3 292
foreach ($key in 'format','repo','tag','commit','channel','file','size','sha256') {
    Reset-Fixture
    $script:description[$key]='wrong'
    Check $key reject 3
}
Reset-Fixture
$script:description.tag='v292'
Check mismatchedTag reject 3
$script:description.tag='v291'
$script:description.size=134217729
Check oversized reject 3
$script:description.size=2
Check exceeded reject 4
$script:description.size=4
Check short reject 4
$script:description.size=3
$script:payload='bad'
Check hash reject 4
foreach ($url in 'https://github.com/login','https://github.com.evil.invalid/x','http://release-assets.githubusercontent.com/x',
    'https://user@release-assets.githubusercontent.com/x','https://objects.githubusercontent.com:444/x',$zipUrl) {
    Reset-Fixture
    $script:nextUrl=$url
    Check redirect reject 1
}
foreach ($status in 401,403,429,500,503) {
    Reset-Fixture
    $script:first=$status
    Check unavailable reject 1
    $script:first=404
    $script:apiCode=$status
    Check fallbackFailure reject 2
}
Reset-Fixture
$script:first=404
Check oldRelease download 3
$script:rest.draft=$true
Check draft reject 2
$script:rest.draft=$false
$script:rest.prerelease=$true
Check preview reject 2
$script:rest.prerelease=$false
$script:asset.browser_download_url='https://example.invalid/file'
Check wrongUrl reject 2
$script:asset.browser_download_url=$zipUrl
$script:asset.digest=''
Check noDigest reject 2
Write-Host "PASS $script:checks public updater cases ($($PSVersionTable.PSVersion))"
