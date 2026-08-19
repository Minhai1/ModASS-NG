@echo off
setlocal
set "MODASS_DIR=%~dp0"

"%SystemRoot%\System32\regsvr32.exe" /s "%MODASS_DIR%ModASSMpcFilter.dll"
if errorlevel 1 (
  echo Failed to register ModASSMpcFilter.dll.
  pause
  exit /b 1
)

start "MPC-HC ModASS-NG" "%MODASS_DIR%mpc-hc64.exe" %*
