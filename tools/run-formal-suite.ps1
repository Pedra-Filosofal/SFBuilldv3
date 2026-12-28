param([switch]$Full)
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'check-tools.ps1')
$options = @()
if ($Full) { $options += '--windows' }
& python (Join-Path $PSScriptRoot 'verify_v3.py') @options
if ($LASTEXITCODE -ne 0) { throw "V3 verification failed (exit $LASTEXITCODE)" }
