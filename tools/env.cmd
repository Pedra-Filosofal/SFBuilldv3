@echo off
rem Use in cmd.exe: call tools\env.cmd
for %%I in ("%~dp0..") do set "SFBUILDV3_ROOT=%%~fI"
set "LEAN_HOME=%SFBUILDV3_ROOT%\toolchains\lean-4.37.1-windows"
set "CBMC_HOME=%SFBUILDV3_ROOT%\toolchains\cbmc-6.11.0"
for %%I in ("%LEAN_HOME%\bin\lean.exe" "%LEAN_HOME%\bin\lake.exe" "%CBMC_HOME%\bin\cbmc.exe") do (
    if not exist "%%~I" (
        echo Missing "%%~I". Run tools\setup-toolchains.ps1 first. 1>&2
        exit /b 1
    )
)
set "PATH=%LEAN_HOME%\bin;%CBMC_HOME%\bin;%PATH%"
exit /b 0
