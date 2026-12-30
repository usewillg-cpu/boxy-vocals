@echo off
cd /d "%~dp0"
cmake -B build -A x64 || goto fail
cmake --build build --config Release || goto fail
echo.
echo DONE. Your plugin folder is:
echo %~dp0build\VocalUnbox_artefacts\Release\VST3
start "" "%~dp0build\VocalUnbox_artefacts\Release\VST3"
pause
exit /b 0
:fail
echo.
echo BUILD FAILED. Copy the error text above.
pause
exit /b 1
