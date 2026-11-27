[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$InputRoot,
    [Parameter(Mandatory=$true)][string]$AuditRoot,
    [string]$EngineRoot = $env:UE4_ROOT,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'output')
)
$ErrorActionPreference = 'Stop'
if (-not $EngineRoot) { throw 'Pass -EngineRoot with a local UE 4.27 installation.' }
$py = Join-Path $EngineRoot 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$pakExe = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealPak.exe'
foreach ($file in @($py,$pakExe)) { if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {throw "Missing: $file"} }
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path
$stage = Join-Path $OutputDirectory 'pak_stage'
& $py (Join-Path $PSScriptRoot 'build_full_ru_locres.py') --input-root $InputRoot --audit-root $AuditRoot --output-root $stage
if ($LASTEXITCODE -ne 0) { throw 'Localization assembly failed.' }
$locres = Join-Path $stage 'VotV\Content\Localization\Game\ru\Game.locres'
if (-not (Test-Path -LiteralPath $locres -PathType Leaf)) {throw "Missing: $locres"}
$response = Join-Path $OutputDirectory 'pak_response_ru_full.txt'
[IO.File]::WriteAllText($response, ('"{0}" "../../../VotV/Content/Localization/Game/ru/Game.locres"' -f $locres), [Text.UTF8Encoding]::new($false))
$output = Join-Path $OutputDirectory 'VotV-RussianFull_99_P.pak'
& $pakExe $output "-create=$response"
if ($LASTEXITCODE -ne 0) { throw 'UnrealPak packing failed.' }
& $pakExe $output -Test
if ($LASTEXITCODE -ne 0) { throw 'UnrealPak validation failed.' }
Write-Output "Packed and validated: $output"
