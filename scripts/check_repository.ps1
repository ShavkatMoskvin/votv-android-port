$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$files = @(& git -C $root ls-files)
if ($LASTEXITCODE -ne 0) {throw 'git ls-files failed'}
$errors = @()
foreach ($file in $files) {
    $item = Get-Item -LiteralPath (Join-Path $root $file)
    if ($item.Length -gt 10MB) { $errors += "File over 10 MiB: $file" }
    if ($file -match '(?i)(\.(pak|apk|sav|so|a|lib|pdb|key|pem|jks|keystore)$|(^|/)(Backups|Intermediate|DerivedDataCache|\.gradle|Binaries|Saved)/|(^|/)\.env($|\.))') { $errors += "Forbidden file: $file" }
}
if ($errors.Count) {throw ($errors -join "`n")}
Write-Output "Repository gate passed: $($files.Count) tracked files; no prohibited paths or files over 10 MiB."
