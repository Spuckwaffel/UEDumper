@echo off
setlocal EnableDelayedExpansion

set "CONFIGURATION=release"
set "CLEAN=0"
set /a JOBS=%NUMBER_OF_PROCESSORS% * 8 / 10
if %JOBS% LSS 1 set "JOBS=1"

:parse
if "%~1"=="" goto parsed

if /i "%~1"=="debug" (
    set "CONFIGURATION=debug"
    shift
    goto parse
)

if /i "%~1"=="release" (
    set "CONFIGURATION=release"
    shift
    goto parse
)

if /i "%~1"=="--clean" (
    set "CLEAN=1"
    shift
    goto parse
)

if /i "%~1"=="--jobs" (
    if "%~2"=="" goto usage_error
    set "JOBS=%~2"
    shift
    shift
    goto parse
)

if /i "%~1"=="-h" goto usage
if /i "%~1"=="--help" goto usage

echo Unknown option: %~1
goto usage_error

:parsed
where cl >nul 2>nul
if errorlevel 1 call :setup_msvc
if errorlevel 1 exit /b 1

for %%T in (cmake ninja) do (
    where %%T >nul 2>nul
    if errorlevel 1 (
        echo %%T was not found. Install the "C++ CMake tools for Windows" component of Visual Studio.
        exit /b 1
    )
)

set "PROJECT_DIRECTORY=%~dp0"
set "PRESET=windows-msvc-%CONFIGURATION%"
set "CACHE_DIRECTORY=%PROJECT_DIRECTORY%Output\Cache\%PRESET%"

pushd "%PROJECT_DIRECTORY%"

if "%CLEAN%"=="1" if exist "!CACHE_DIRECTORY!" (
    echo Removing !CACHE_DIRECTORY!
    rmdir /s /q "!CACHE_DIRECTORY!"
)

cmake --preset %PRESET%
if errorlevel 1 goto failed

cmake --build --preset %PRESET% --parallel %JOBS%
if errorlevel 1 goto failed

set "OUTPUT_CONFIGURATION=Release"
if /i "%CONFIGURATION%"=="debug" set "OUTPUT_CONFIGURATION=Debug"

echo.
set "OUTPUT_PATH=!PROJECT_DIRECTORY!Output\Windows\!OUTPUT_CONFIGURATION!\MDKTest.exe"
if exist "!OUTPUT_PATH!" (
    echo Built !OUTPUT_PATH!
) else (
    echo Built the MDK library. MDKTest needs a generated MDK ^(MDKImports.h^).
)
popd
exit /b 0

:failed
popd
echo Build failed.
exit /b 1

:setup_msvc
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"

if not exist "!VSWHERE!" (
    echo Visual Studio was not found. Install Visual Studio 2022 with the "Desktop development with C++" workload.
    exit /b 1
)

set "VS_PATH="
for /f "usebackq delims=" %%P in (`""!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath"`) do set "VS_PATH=%%P"

if not defined VS_PATH (
    echo No Visual Studio installation with the MSVC x64 tools was found.
    exit /b 1
)

call "!VS_PATH!\VC\Auxiliary\Build\vcvars64.bat" >nul
exit /b %errorlevel%

:usage
echo Usage: build.bat [debug^|release] [options]
echo.
echo Options:
echo   --clean     Delete the build cache before configuring
echo   --jobs N    Parallel jobs (default: 80%% of CPU cores)
echo   -h, --help  Show this help
exit /b 0

:usage_error
call :usage
exit /b 1
