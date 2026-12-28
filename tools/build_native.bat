@echo off
setlocal
set "VSCMD=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat"
set "NINJA=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
call "%VSCMD%" -arch=amd64 -host_arch=amd64 >nul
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

:end
endlocal
