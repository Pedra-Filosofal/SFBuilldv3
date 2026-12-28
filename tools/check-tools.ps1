$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'env.ps1')
function Test-ToolVersion([string]$tool, [string]$pattern) {
    $version = & $tool --version
    if ($LASTEXITCODE -ne 0 -or $version -notmatch $pattern) {
        throw "Unexpected version for $tool ($version)"
    }
    Write-Host $version
}
Test-ToolVersion "$env:LEAN_HOME\bin\lean.exe" 'Lean \(version 4\.37\.1,'
Test-ToolVersion "$env:LEAN_HOME\bin\lake.exe" 'Lean version 4\.37\.1\)'
Test-ToolVersion "$env:CBMC_HOME\bin\cbmc.exe" '^6\.11\.0\b'
Get-Command gcc.exe -ErrorAction Stop | Out-Null
$smoke = Join-Path $env:SFBUILDV3_ROOT 'tests\smoke'
& lean.exe (Join-Path $smoke 'LeanSmoke.lean')
if ($LASTEXITCODE -ne 0) { throw 'Lean smoke proof failed' }
& cbmc.exe --gcc --function main (Join-Path $smoke 'cbmc_smoke.c') | Select-Object -Last 6
if ($LASTEXITCODE -ne 0) { throw 'CBMC smoke verification failed' }
Write-Host 'Toolchains OK'
