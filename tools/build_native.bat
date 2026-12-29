@echo off
setlocal
rem Portable MSVC discovery via vswhere.exe (Community/Pro/Enterprise/BuildTools).
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vswhere
set "VSINSTALL="
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL goto no_toolchain
set "VSCMD=%VSINSTALL%\Common7\Tools\VsDevCmd.bat"
if not exist "%VSCMD%" goto no_devcmd
set "NINJA=%VSINSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if not exist "%NINJA%" set "NINJA=ninja"
call "%VSCMD%" -arch=amd64 -host_arch=amd64 >nul
if errorlevel 1 exit /b 1
if "%~1"=="configure" goto configure
if "%~1"=="test" goto test
if "%~1"=="deps" goto deps
goto build

:configure
cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM="%NINJA%"
goto end

:build
cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM="%NINJA%" >nul
if errorlevel 1 exit /b 1
cmake --build native/build --parallel
goto end

:test
ctest --test-dir native/build --output-on-failure
exit /b %errorlevel%

:deps
dumpbin /dependents native\build\vibezoo.exe
goto end

:no_vswhere
echo [build_native] vswhere.exe not found. Install Visual Studio or Build Tools for C++ x64. 1>&2
exit /b 1

:no_toolchain
echo [build_native] No Visual Studio installation with the MSVC x64 toolchain was found via vswhere.exe. 1>&2
exit /b 1

:no_devcmd
echo [build_native] VsDevCmd.bat not found under "%VSINSTALL%". 1>&2
exit /b 1

:end
endlocal
