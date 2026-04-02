@echo off
:: Convenience script — configure and build the entire OpenWinBot suite.
:: Requires: CMake 3.21+, Visual Studio 2022 (or any generator you prefer).

setlocal

set BUILD_DIR=build
set CONFIG=Release

if not exist %BUILD_DIR% mkdir %BUILD_DIR%

echo [OpenWinBot] Configuring...
cmake -S . -B %BUILD_DIR% -DCMAKE_BUILD_TYPE=%CONFIG%
if errorlevel 1 goto :error

echo [OpenWinBot] Building...
cmake --build %BUILD_DIR% --config %CONFIG% --parallel
if errorlevel 1 goto :error

echo.
echo [OpenWinBot] Build succeeded.
echo   win-observer : %BUILD_DIR%\bin\%CONFIG%\win-observer.exe
echo   win-actuator : %BUILD_DIR%\bin\%CONFIG%\win-actuator.exe
goto :eof

:error
echo [OpenWinBot] Build FAILED.
exit /b 1
