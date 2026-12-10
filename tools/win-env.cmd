@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Sets up the MSVC environment of the host architecture for local builds: tools\win-env.cmd <command...>
setlocal EnableDelayedExpansion
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"!VSWHERE!" -latest -prerelease -products * -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio not found 1>&2
    exit /b 1
)
set "VCVARS=vcvars64.bat"
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set "VCVARS=vcvarsarm64.bat"
rem Toolset v143 (MSVC 14.4x): v145 of Visual Studio 2026 no longer supports Windows 7.
call "%VSDIR%\VC\Auxiliary\Build\%VCVARS%" -vcvars_ver=14.4 >nul || exit /b 1
if not defined VCPKG_ROOT set "VCPKG_ROOT=%VSDIR%\VC\vcpkg"
%*
