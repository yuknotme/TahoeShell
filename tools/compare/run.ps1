# Сравнение «наш ↔ эталон» по заданию: .\tools\compare\run.ps1 cc-wifi [zoom]
# Рисует образец (TahoeShell.exe --specimen) и складывает эталон | наш | разница в build\compare\<имя>-cmp.png.
param([Parameter(Mandatory)][string]$Name, [int]$Zoom = 3)
$root = Resolve-Path "$PSScriptRoot\..\.."
$job = "$PSScriptRoot\$Name.json"
New-Item -ItemType Directory -Force "$root\build\compare" | Out-Null
$p = Start-Process -FilePath "$root\build\Release\TahoeShell.exe" -ArgumentList '--specimen', "`"$job`"", '--config', "`"$root\config`"" -Wait -PassThru
if ($p.ExitCode -ne 0) { Write-Error "specimen: код $($p.ExitCode)"; exit 1 }
# Кусок эталона берём из задания (поля image и crop)
$text = (Get-Content $job -Raw -Encoding UTF8) -replace '(?m)^\s*//.*$', ''
$j = $text | ConvertFrom-Json
$ref = Join-Path $PSScriptRoot $j.image
$c = $j.crop
$py = "$env:TEMP\claude-fonttools\Scripts\python.exe"
& $py -I "$PSScriptRoot\compare.py" $ref $c[0] $c[1] $c[2] $c[3] "$root\build\compare\$Name-ours.png" "$root\build\compare\$Name-cmp.png" $Zoom
Write-Output "$root\build\compare\$Name-cmp.png"
