@echo off
REM ============================================================================
REM  build_windows.bat  -  DataRecoveryDeepScan one-shot Windows build
REM
REM  Detects Visual Studio 2019 in this order:
REM     1) vswhere (Microsoft's recommended discovery tool)
REM     2) Known paths under "Program Files (x86)\Microsoft Visual Studio\2019\":
REM            Enterprise -> Professional -> Community -> BuildTools
REM     3) Same under "Program Files\Microsoft Visual Studio\2019\"
REM
REM  Builds both Debug and Release with the NMake Makefiles generator (which
REM  bypasses MSBuild and works reliably regardless of MSBuild's PATH-length
REM  quirks).
REM
REM  Outputs:
REM     build_debug\bin\Debug\DataRecoveryDeepScan.exe
REM     build_release\bin\Release\DataRecoveryDeepScan.exe
REM ============================================================================

setlocal EnableExtensions EnableDelayedExpansion

set "SCRIPT_DIR=%~dp0"
if "%SCRIPT_DIR:~-1%"=="\" set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"

set "BUILD_DIR_DEBUG=%SCRIPT_DIR%\build_debug"
set "BUILD_DIR_RELEASE=%SCRIPT_DIR%\build_release"
set "VCVARS="
set "VS_FOUND_LABEL="

echo.
echo ============================================================================
echo  DataRecoveryDeepScan - Windows Build
echo ============================================================================
echo.

REM ----------------------------------------------------------------------------
REM  Step 1: try vswhere
REM ----------------------------------------------------------------------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"

if exist "%VSWHERE%" (
    echo [info]  Using vswhere: "%VSWHERE%"

    REM IDE editions (any product) - prefer this over BuildTools.
    for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -version "[16.0,17.0)" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
            set "VS_FOUND_LABEL=Visual Studio 2019 (IDE) at %%I"
            goto :vsfound
        )
    )

    REM Build Tools fallback.
    for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -version "[16.0,17.0)" -products Microsoft.VisualStudio.Product.BuildTools -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
            set "VS_FOUND_LABEL=Visual Studio 2019 Build Tools at %%I"
            goto :vsfound
        )
    )
) else (
    echo [info]  vswhere not present; falling back to known paths.
)

REM ----------------------------------------------------------------------------
REM  Step 2: fallback to known paths
REM ----------------------------------------------------------------------------
set "PF86=%ProgramFiles(x86)%"
if "%PF86%"=="" set "PF86=%ProgramFiles%"
set "PF64=%ProgramFiles%"

REM IDE editions first (most informative diagnostics if mismatched).
for %%E in (Enterprise Professional Community) do (
    if exist "!PF86!\Microsoft Visual Studio\2019\%%E\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=!PF86!\Microsoft Visual Studio\2019\%%E\VC\Auxiliary\Build\vcvars64.bat"
        set "VS_FOUND_LABEL=Visual Studio 2019 %%E"
        goto :vsfound
    )
    if exist "!PF64!\Microsoft Visual Studio\2019\%%E\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=!PF64!\Microsoft Visual Studio\2019\%%E\VC\Auxiliary\Build\vcvars64.bat"
        set "VS_FOUND_LABEL=Visual Studio 2019 %%E"
        goto :vsfound
    )
)

REM Then Build Tools.
if exist "!PF86!\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=!PF86!\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    set "VS_FOUND_LABEL=Visual Studio 2019 Build Tools"
    goto :vsfound
)
if exist "!PF64!\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=!PF64!\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    set "VS_FOUND_LABEL=Visual Studio 2019 Build Tools"
    goto :vsfound
)

REM ----------------------------------------------------------------------------
REM  Not found - emit a clear error and exit
REM ----------------------------------------------------------------------------
echo.
echo [error] Visual Studio 2019 is not installed.
echo.
echo The build script could not find any of:
echo.
echo   IDE:
echo     %PF86%\Microsoft Visual Studio\2019\Enterprise\
echo     %PF86%\Microsoft Visual Studio\2019\Professional\
echo     %PF86%\Microsoft Visual Studio\2019\Community\
echo   Build Tools:
echo     %PF86%\Microsoft Visual Studio\2019\BuildTools\
echo.
echo Please install one of the following ^(and include the
echo "Desktop development with C++" / "MSVC v142 - VS 2019 C++ x64/x86 build tools"
echo workload^):
echo.
echo   - Visual Studio 2019 ^(Community is free^):
echo       https://visualstudio.microsoft.com/vs/older-downloads/
echo   - Visual Studio 2019 Build Tools ^(headless, smaller^):
echo       https://visualstudio.microsoft.com/downloads/  ^(scroll to Build Tools^)
echo.
echo Aborting.
exit /b 2

:vsfound
echo [ ok ]  Found: !VS_FOUND_LABEL!
echo [info]  vcvars64: "!VCVARS!"
echo.

REM ----------------------------------------------------------------------------
REM  Step 3: enter the VS toolchain environment
REM ----------------------------------------------------------------------------
echo [info]  Initialising MSVC x64 environment...
call "!VCVARS!" >nul 2>&1
if errorlevel 1 (
    echo [error] vcvars64.bat failed to initialise.
    exit /b 3
)

where cmake >nul 2>&1
if errorlevel 1 (
    echo [error] cmake.exe is not on PATH after running vcvars64.
    echo         Install CMake 3.20+ from https://cmake.org/download/
    exit /b 4
)

where nmake >nul 2>&1
if errorlevel 1 (
    echo [error] nmake.exe is not on PATH after running vcvars64.
    echo         The selected VS install is missing the C++ build tools workload.
    exit /b 5
)

REM ----------------------------------------------------------------------------
REM  Step 4: configure + build Debug
REM ----------------------------------------------------------------------------
echo.
echo ----------------------------------------------------------------------------
echo  [1/2] Configuring + building DEBUG
echo ----------------------------------------------------------------------------
cmake -S "%SCRIPT_DIR%" -B "%BUILD_DIR_DEBUG%" -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Debug
if errorlevel 1 (
    echo [error] CMake configure ^(Debug^) failed.
    exit /b 6
)
cmake --build "%BUILD_DIR_DEBUG%" --config Debug
if errorlevel 1 (
    echo [error] Debug build failed.
    exit /b 7
)

REM ----------------------------------------------------------------------------
REM  Step 5: configure + build Release
REM ----------------------------------------------------------------------------
echo.
echo ----------------------------------------------------------------------------
echo  [2/2] Configuring + building RELEASE
echo ----------------------------------------------------------------------------
cmake -S "%SCRIPT_DIR%" -B "%BUILD_DIR_RELEASE%" -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
    echo [error] CMake configure ^(Release^) failed.
    exit /b 8
)
cmake --build "%BUILD_DIR_RELEASE%" --config Release
if errorlevel 1 (
    echo [error] Release build failed.
    exit /b 9
)

REM ----------------------------------------------------------------------------
REM  Done
REM ----------------------------------------------------------------------------
set "DEBUG_EXE=%BUILD_DIR_DEBUG%\bin\Debug\DataRecoveryDeepScan.exe"
set "RELEASE_EXE=%BUILD_DIR_RELEASE%\bin\Release\DataRecoveryDeepScan.exe"

echo.
echo ============================================================================
echo  BUILD COMPLETE
echo ============================================================================
echo  Toolchain : !VS_FOUND_LABEL!
echo  Debug     : %DEBUG_EXE%
if exist "%DEBUG_EXE%"   (echo            ^(present^)) else (echo            [warning] not found at expected path)
echo  Release   : %RELEASE_EXE%
if exist "%RELEASE_EXE%" (echo            ^(present^)) else (echo            [warning] not found at expected path)
echo ============================================================================
echo.

endlocal
exit /b 0
