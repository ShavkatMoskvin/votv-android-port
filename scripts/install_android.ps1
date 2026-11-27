[CmdletBinding()]
param(
    [string]$ReleaseDir = $PSScriptRoot,
    [string]$PcPath,
    [string]$Serial,
    [string]$AdbPath
)
$ErrorActionPreference = 'Stop'

function Get-ReleaseFile([string]$Name) {
    foreach ($folder in @($ReleaseDir, (Join-Path $ReleaseDir 'apk'), (Join-Path $ReleaseDir 'paks'))) {
        $candidate = Join-Path $folder $Name
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return (Get-Item -LiteralPath $candidate).FullName }
    }
    throw "Missing release file: $Name. Download all release assets into ReleaseDir."
}
function Find-Original([string]$Path) {
    if (-not $Path) { return }
    if ((Test-Path -LiteralPath $Path -PathType Leaf) -and (Split-Path -Leaf $Path) -eq 'VotV-WindowsNoEditor.pak') {
        return (Get-Item -LiteralPath $Path).FullName
    }
    foreach ($rel in @('VotV\Content\Paks\VotV-WindowsNoEditor.pak','WindowsNoEditor\VotV\Content\Paks\VotV-WindowsNoEditor.pak','Content\Paks\VotV-WindowsNoEditor.pak','VotV-WindowsNoEditor.pak')) {
        $candidate = Join-Path $Path $rel
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return (Get-Item -LiteralPath $candidate).FullName }
    }
}
try {
    $ReleaseDir = (Resolve-Path -LiteralPath $ReleaseDir).Path
    if (-not $AdbPath) {
        $command = Get-Command adb.exe -ErrorAction SilentlyContinue
        if ($command) { $AdbPath = $command.Source }
        elseif ($env:LOCALAPPDATA -and (Test-Path -LiteralPath "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe")) {
            $AdbPath = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
        } else { throw 'Install Android SDK Platform-Tools and add adb.exe to PATH: https://developer.android.com/tools/releases/platform-tools' }
    }
    if (-not (Test-Path -LiteralPath $AdbPath -PathType Leaf)) { throw "adb.exe not found: $AdbPath" }
    $devices = @(& $AdbPath devices)
    if ($LASTEXITCODE -ne 0) { throw 'adb devices failed.' }
    $connected = @($devices | Where-Object { $_ -match '^\S+\s+device\s*$' } | ForEach-Object { ($_ -split '\s+')[0] })
    if ($Serial) {
        if ($Serial -notin $connected) { throw 'Selected device is not ready. Unlock the phone and authorize USB debugging.' }
    } elseif ($connected.Count -eq 1) { $Serial = $connected[0] }
    else { throw "Expected one authorized phone; found $($connected.Count). Check adb devices or pass -Serial." }
    $deviceArgs = @('-s',$Serial)
    function Invoke-Adb([string[]]$Arguments) {
        & $AdbPath @deviceArgs @Arguments
        if ($LASTEXITCODE -ne 0) { throw "adb failed (exit $LASTEXITCODE): $($Arguments[0])" }
    }
    $sdk = [int]((Invoke-Adb -Arguments @('shell','getprop ro.build.version.sdk') | Out-String).Trim())
    $abi = (Invoke-Adb -Arguments @('shell','getprop ro.product.cpu.abilist') | Out-String).Trim()
    if ($sdk -lt 26 -or $abi -notmatch 'arm64-v8a') { throw 'This APK requires Android 8.0+ and an ARM64 Android userspace.' }
    $apk = Get-ReleaseFile 'VotV-Android-Shipping-arm64.apk'
    $startup = Get-ReleaseFile 'UE4CommandLine.txt'
    $requiredPaks = @('VotV-AndroidProbe_P.pak','VotV-Fix_10_P.pak','VotV-Fix_11_P.pak','VotV-Fix_12_P.pak','VotV-RenderStart_SM5_7_P.pak','VotV-RenderStart_SM5_8_P.pak','VotV-RussianFull_99_P.pak','VotV-ScriptCPU_1_P.pak')
    $patches = @($requiredPaks | ForEach-Object { Get-ReleaseFile $_ })
    # Include additional PAKs placed alongside the release, never take mods from the PC game's folder.
    foreach ($folder in @($ReleaseDir,(Join-Path $ReleaseDir 'paks'),(Split-Path -Parent $apk))) {
        if (Test-Path -LiteralPath $folder -PathType Container) {
            foreach ($file in @(Get-ChildItem -LiteralPath $folder -File -Filter '*.pak')) {
                if ($file.Name -eq 'VotV-WindowsNoEditor.pak') { continue }
                if ($file.Name -notin @($patches | ForEach-Object { Split-Path -Leaf $_ })) { $patches += $file.FullName }
            }
        }
    }
    foreach ($file in $patches) {
        if ((Split-Path -Leaf $file) -notmatch '^[A-Za-z0-9._-]+\.pak$') { throw 'PAK filenames must contain only ASCII letters, digits, dots, dashes or underscores.' }
    }
    $manifest = Join-Path $ReleaseDir 'SHA256SUMS.txt'
    if (-not (Test-Path -LiteralPath $manifest)) { throw 'Missing SHA256SUMS.txt. Download it from the same release.' }
    $hashes = @{}
    foreach ($line in Get-Content -LiteralPath $manifest) {
        if ($line -match '^([A-Fa-f0-9]{64})\s+\*?(.+)$') { $hashes[$matches[2]] = $matches[1] }
    }
    foreach ($file in @($apk,$startup) + $patches) {
        $name = Split-Path -Leaf $file
        if (-not $hashes.ContainsKey($name)) { throw "No release checksum for $name. Use a matching manifest for additional PAKs." }
        Write-Host "Verifying $name..."
        if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $hashes[$name]) { throw "SHA256 mismatch: $name" }
    }
    $original = Find-Original $PcPath
    if ($PcPath -and -not $original) { throw 'Original VotV-WindowsNoEditor.pak not found at PcPath.' }
    if (-not $original) {
        foreach ($candidate in @($ReleaseDir,(Join-Path ([Environment]::GetFolderPath('Desktop')) 'WindowsNoEditor'),(Join-Path ([Environment]::GetFolderPath('Desktop')) 'VotV'),(Join-Path $env:USERPROFILE 'Downloads\WindowsNoEditor'))) {
            $original = Find-Original $candidate
            if ($original) { break }
        }
    }
    if (-not $original) { $original = Find-Original (Read-Host 'Path to extracted official PC game folder (or VotV-WindowsNoEditor.pak)') }
    if (-not $original) { throw 'Original PAK not found. Get the PC game yourself from https://mrdrnose.itch.io/votv' }
    # Local staging doubles the largest file temporarily. Check BEFORE installing anything.
    $allFiles = @($original) + $patches + @($startup)
    $sizes = @($allFiles | ForEach-Object { (Get-Item -LiteralPath $_).Length })
    $requiredBytes = ($sizes | Measure-Object -Sum).Sum + ($sizes | Measure-Object -Maximum).Maximum + 512MB
    $df = (Invoke-Adb -Arguments @('shell','df -k /data/local/tmp') | Out-String).Trim() -split '\r?\n'
    $columns = ($df[-1].Trim() -split '\s+')
    if ($columns.Count -ge 4 -and $columns[3] -match '^\d+$') {
        if ([double]$columns[3]*1024 -lt $requiredBytes) { throw ('Not enough temporary storage. Free at least {0:N1} GiB, then retry.' -f ($requiredBytes/1GB)) }
    } else { Write-Warning ('Could not read free storage. Allow at least {0:N1} GiB for this installation.' -f ($requiredBytes/1GB)) }
    $id = [Guid]::NewGuid().ToString('N')
    $temporary = "/data/local/tmp/votv-install-$id"
    $phoneRoot = '/sdcard/Android/data/com.votv.probe/files/UE4Game/VotV'
    $pakDestination = "$phoneRoot/VotV/Content/Paks"
    Write-Host 'Installing APK with data preservation (adb install -r)...'
    Invoke-Adb -Arguments @('install','-r',$apk)
    Invoke-Adb -Arguments @('shell','am force-stop com.votv.probe')
    Invoke-Adb -Arguments @('shell',"mkdir -p '$pakDestination' '$temporary'")
    foreach ($file in $allFiles) {
        $name = Split-Path -Leaf $file
        $destination = if ($name -eq 'UE4CommandLine.txt') { $phoneRoot } else { $pakDestination }
        $staged = "$temporary/$name"
        $pending = "$destination/$name.installing-$id"
        try {
            Write-Host "Copying $name via /data/local/tmp..."
            Invoke-Adb -Arguments @('push',$file,$staged)
            Invoke-Adb -Arguments @('shell',"cp '$staged' '$pending'")
            $remoteSize = (Invoke-Adb -Arguments @('shell',"stat -c %s '$pending'") | Out-String).Trim()
            if ($remoteSize -ne [string](Get-Item -LiteralPath $file).Length) { throw "Device size mismatch: $name" }
            if ($name -eq 'UE4CommandLine.txt') {
                Invoke-Adb -Arguments @('shell',"if [ -f '$destination/$name' ]; then cp '$destination/$name' '$destination/$name.previous-$id'; fi")
            }
            Invoke-Adb -Arguments @('shell',"mv -f '$pending' '$destination/$name'")
        } finally {
            # Only our own temporary files; never remove app data, saves or other PAKs.
            & $AdbPath @deviceArgs shell "rm -f '$staged' '$pending'" | Out-Null
        }
    }
    & $AdbPath @deviceArgs shell "rmdir '$temporary'" | Out-Null
    Write-Host "Installed $($patches.Count + 1) PAKs and UE4CommandLine.txt; device file sizes verified. Launch VotV Probe on the phone."
    Write-Host 'First shader compilation can take time. Existing saves were not deleted.'
    exit 0
} catch {
    Write-Error $_ -ErrorAction Continue
    exit 1
}
