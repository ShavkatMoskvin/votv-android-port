[CmdletBinding()]
param([string]$PcPath, [string]$ReleaseDir = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
try {
    $name = 'VotV-RussianFull_99_P.pak'
    $source = @((Join-Path $ReleaseDir $name),(Join-Path $ReleaseDir "paks\$name")) | Where-Object {Test-Path -LiteralPath $_ -PathType Leaf} | Select-Object -First 1
    if (-not $source) { throw "Download $name into ReleaseDir first." }
    if (-not $PcPath) { $PcPath = Read-Host 'Path to extracted PC game folder (WindowsNoEditor or VotV)' }
    $paks = @((Join-Path $PcPath 'VotV\Content\Paks'),(Join-Path $PcPath 'WindowsNoEditor\VotV\Content\Paks'),(Join-Path $PcPath 'Content\Paks'),$PcPath) | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'VotV-WindowsNoEditor.pak') -PathType Leaf } | Select-Object -First 1
    if (-not $paks) { throw 'Cannot find VotV/Content/Paks containing the original PC PAK.' }
    $manifest = Join-Path $ReleaseDir 'SHA256SUMS.txt'
    $hash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
    if (Test-Path -LiteralPath $manifest) {
        $line = @(Get-Content -LiteralPath $manifest | Where-Object { $_ -match ('^[a-fA-F0-9]{64}\s+\*?' + [regex]::Escape($name) + '$') })
        if ($line.Count -ne 1 -or ($line[0] -split '\s+')[0] -ne $hash) { throw 'Russian PAK checksum mismatch or missing manifest entry.' }
    }
    $destination = Join-Path $paks $name
    if ((Test-Path -LiteralPath $destination) -and (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash -eq $hash) {
        Write-Host 'The same Russian localization is already installed.'
        exit 0
    }
    if (Test-Path -LiteralPath $destination) {
        $backup = "$destination.previous-$(Get-Date -Format 'yyyyMMdd-HHmmss')-$([Guid]::NewGuid().ToString('N').Substring(0,8)).disabled"
        Copy-Item -LiteralPath $destination -Destination $backup
        Write-Host "Previous localization backed up: $backup"
    }
    Copy-Item -LiteralPath $source -Destination $destination -Force
    if ((Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash -ne $hash) { throw 'Installed PAK verification failed.' }
    Write-Host "Installed and verified: $destination"
    Write-Host 'Select Russian in game language settings. Save files were not touched.'
    exit 0
} catch {
    Write-Error $_ -ErrorAction Continue
    exit 1
}
