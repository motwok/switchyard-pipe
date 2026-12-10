@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Local gate: Windows and Linux (container) coverage, merged.
setlocal
cd /d "%~dp0.."
call tools\coverage-windows.cmd >build\coverage-windows.log 2>&1 || (type build\coverage-windows.log & exit /b 1)
docker run --rm -v "%CD%:/src" -v switchyard-pipe-vcpkg-cache:/root/.cache/vcpkg switchyard-pipe-linux-build sh tools/coverage-posix.sh >build\coverage-linux.log 2>&1 || (type build\coverage-linux.log & exit /b 1)
docker run --rm -v "%CD%:/src" switchyard-pipe-linux-build python3 tools/coverage_merge.py --not-measured src/platform/macos/ --out build/coverage-merged.xml build/coverage-linux.xml build/coverage-windows.xml
