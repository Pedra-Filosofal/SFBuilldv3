$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'run-formal-suite.ps1') -Full
