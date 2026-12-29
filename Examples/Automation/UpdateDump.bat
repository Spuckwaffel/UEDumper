@echo off
setlocal

if "%~2"=="" (
    echo Usage: UpdateDump.bat ^<UEDumper folder^> ^<game executable^>
    exit /b 1
)

for /f %%d in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd"') do set "today=%%d"

set "outputFolder=Dumps\%~n2-%today%"

"%~1\UEDumperCLI.exe" dump --process "%~2" --save-config --all --output "%outputFolder%"
if errorlevel 1 exit /b %errorlevel%

echo Wrote %outputFolder%
