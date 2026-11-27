[CmdletBinding()]
param(
    [ValidateSet('Development','Shipping')][string]$Configuration = 'Shipping',
    [string]$ProjectPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'src\VotV.uproject'),
    [string]$EngineRoot = $env:UE4_ROOT,
    [string]$AndroidSdkRoot = $env:ANDROID_HOME,
    [string]$NdkRoot = $env:NDKROOT,
    [string]$JavaRoot = $env:JAVA_HOME
)
$ErrorActionPreference = 'Stop'
if (-not $EngineRoot -and (Test-Path -LiteralPath 'D:\UE_4.27')) { $EngineRoot = 'D:\UE_4.27' }
if (-not $AndroidSdkRoot) { $AndroidSdkRoot = Join-Path $env:LOCALAPPDATA 'Android\Sdk' }
if (-not $NdkRoot) { $NdkRoot = Join-Path $AndroidSdkRoot 'ndk\21.4.7075529' }
if (-not $EngineRoot) { throw 'Pass -EngineRoot with a local UE 4.27 installation.' }
$builder = Join-Path $EngineRoot 'Engine\Build\BatchFiles\Build.bat'
foreach ($required in @($ProjectPath,$builder)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Missing: $required" }
}
foreach ($required in @($AndroidSdkRoot,$NdkRoot,$JavaRoot)) {
    if (-not $required -or -not (Test-Path -LiteralPath $required -PathType Container)) { throw 'Pass existing -AndroidSdkRoot, -NdkRoot (r21e) and -JavaRoot (JDK11).' }
}
$projectDir = Split-Path -Parent $ProjectPath
$lib = Join-Path $projectDir 'Source\ThirdParty\CoopDeps\lib\Android\ARM64\libGameNetworkingSockets_s.a'
if (-not (Test-Path -LiteralPath $lib)) { throw 'CoopDeps libraries are intentionally excluded from Git. Restore local dependencies first; see README.md.' }
$reportDir = Join-Path $projectDir 'Saved\BuildLogs'
New-Item -ItemType Directory -Path $reportDir -Force | Out-Null
$log = Join-Path $reportDir 'android-touch-build.log'
$result = Join-Path $reportDir 'build-result.json'
@{exitCode=$null;startedAt=(Get-Date -Format o);status='building';project=$ProjectPath;deviceLaunched=$false} | ConvertTo-Json | Set-Content -LiteralPath $result -Encoding UTF8
$oldNdk = $env:NDKROOT; $oldJava = $env:JAVA_HOME; $oldAndroid = $env:ANDROID_HOME
$code = 1
try {
    $env:NDKROOT=$NdkRoot; $env:JAVA_HOME=$JavaRoot; $env:ANDROID_HOME=$AndroidSdkRoot
    & $builder VotV Android $Configuration "-Project=$ProjectPath" -NoHotReloadFromIDE -MaxParallelActions=1 -deploy 2>&1 | Out-File -LiteralPath $log -Encoding UTF8
    $code = $LASTEXITCODE
} finally {
    $env:NDKROOT=$oldNdk; $env:JAVA_HOME=$oldJava; $env:ANDROID_HOME=$oldAndroid
    @{exitCode=$code;finishedAt=(Get-Date -Format o);project=$ProjectPath;deviceLaunched=$false} | ConvertTo-Json | Set-Content -LiteralPath $result -Encoding UTF8
}
Get-Content -LiteralPath $log -Tail 15
Write-Output "ANDROID_TOUCH_BUILD_EXIT=$code"
exit $code
