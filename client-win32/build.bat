@echo off
rem yacs-win32 -- build with MSVC (developer command prompt) or MinGW.
rem Preferred XP-compatible toolchain: MSVC with v141_xp toolset, or
rem MinGW-w64 i686 with -mcrtdll=msvcrt-os (see Makefile).

where mingw32-make >nul 2>nul
if %errorlevel%==0 (
    mingw32-make %*
    goto :eof
)

where make >nul 2>nul
if %errorlevel%==0 (
    make %*
    goto :eof
)

echo No make found. Install MinGW-w64 (i686) or use WSL/MSYS2 to build.
exit /b 1
