@echo off
rem Configures, builds the DLL and every test, and runs what can be checked without the game.
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set CM="C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
%CM% -S "%ROOT%" -B "%ROOT%\build" || exit /b 1
%CM% --build "%ROOT%\build" --target WTSAPI32 offset_test tests || exit /b 1
for %%T in ("%ROOT%\tests\*_test.cpp") do "%ROOT%\build\%%~nT.exe" || exit /b 1
uv run --no-project python "%ROOT%\tools\offsets\check_gates.py" || exit /b 1
