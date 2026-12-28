# Dot-source with: . .\tools\env.ps1
& {
    $root = Split-Path -Parent $PSScriptRoot
    $lean = Join-Path $root 'toolchains\lean-4.37.1-windows'
    $cbmc = Join-Path $root 'toolchains\cbmc-6.11.0'
    foreach ($exe in @("$lean\bin\lean.exe", "$lean\bin\lake.exe", "$cbmc\bin\cbmc.exe")) {
        if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
            throw "Missing $exe. Run tools\setup-toolchains.ps1 first."
        }
    }
    $env:SFBUILDV3_ROOT = $root
    $env:LEAN_HOME = $lean
    $env:CBMC_HOME = $cbmc
    $bins = @("$lean\bin", "$cbmc\bin")
    $env:Path = ($bins + @($env:Path -split ';' | Where-Object { $_ -and $_ -notin $bins })) -join ';'
}
