# Copy only the two portable toolchains. Never mirror or delete files.
param([string]$Source = (Join-Path $PSScriptRoot '..\..\SFBuildv2\toolchains'))
$ErrorActionPreference = 'Stop'
$destination = Join-Path $PSScriptRoot '..\toolchains'
foreach ($name in 'lean-4.37.1-windows', 'cbmc-6.11.0') {
    $from = (Resolve-Path -LiteralPath (Join-Path $Source $name)).Path
    $to = Join-Path $destination $name
    & robocopy.exe $from $to /E /XJ /R:1 /W:1 /MT:8 /NFL /NDL /NP /NJH
    if ($LASTEXITCODE -ge 8) { throw "Failed to copy $name (robocopy $LASTEXITCODE)" }
}
& (Join-Path $PSScriptRoot 'check-tools.ps1')
