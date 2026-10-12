@echo off
rem Runs the deployed SDL2 build. This directory is NOT portable: saves and
rem locks go to C:\ProgramData\NetHack\5.0 and the user profile. Use the
rem sandbox under src/o/cp437-check-20260917 for isolated headless testing.
setlocal
set "DEPLOY=%~dp0..\..\src\o\nethacksdl2"
if not exist "%DEPLOY%\nethacksdl2.exe" (
    echo nethacksdl2.exe not found in %DEPLOY%
    echo Build it first:  cd src ^&^& mingw32-make nethacksdl2
    exit /b 1
)
cd /d "%DEPLOY%"
nethacksdl2.exe %*
endlocal
