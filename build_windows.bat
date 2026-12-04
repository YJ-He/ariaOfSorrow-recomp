@echo off
set MSYSTEM=MINGW64
set CHERE_INVOKING=1
cd /d "%~dp0"
C:\msys64\usr\bin\bash.exe -lc "./scripts/build_windows.sh '%~1' 2>&1 | tee build_windows.log"
echo.
echo Done. You can close this window.
pause
