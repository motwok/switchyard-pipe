@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Builds the Windows coverage preset, runs all tests under OpenCppCoverage and writes build\coverage-windows.xml.
setlocal
cd /d "%~dp0.."
call tools\win-env.cmd cmake --preset windows-x64-coverage >nul || exit /b 1
call tools\win-env.cmd cmake --build --preset windows-x64-coverage || exit /b 1
set "OCC=%ProgramFiles%\OpenCppCoverage\OpenCppCoverage.exe"
set "BIN=build\windows-x64-coverage"
call tools\win-env.cmd "%OCC%" --quiet --sources "%CD%\src" --export_type "cobertura:build\coverage-windows.xml" ^
  --cover_children --working_dir "%CD%" -- ctest --test-dir "%BIN%" --output-on-failure || exit /b 1
echo wrote build\coverage-windows.xml
