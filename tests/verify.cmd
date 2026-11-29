@echo off
setlocal
if "%~1"=="" (
  echo Usage: tests\verify.cmd "Left 4 Dead 2 installation folder"
  exit /b 2
)
set "REFERENCE_GAME=%~f1"
cd /d "%~dp0.."
if not defined L4N_SDK_DIR set "L4N_SDK_DIR=sdk"
if not exist build mkdir build
set "CXX_OPTIONS=/nologo /utf-8 /std:c++17 /EHsc /W4 /WX /permissive- /MT /O2"
cl %CXX_OPTIONS% /I"%L4N_SDK_DIR%" /Fo:build\verify_game_compatibility.obj /Fe:build\verify_game_compatibility.exe tests\verify_game_compatibility.cpp /link /MACHINE:X86 bcrypt.lib shell32.lib
if errorlevel 1 exit /b %errorlevel%
build\verify_game_compatibility.exe "%REFERENCE_GAME%"
if errorlevel 1 exit /b %errorlevel%
cl %CXX_OPTIONS% /Fo:build\verify_lobby_avatars.obj /Fe:build\verify_lobby_avatars.exe tests\verify_lobby_avatars.cpp /link /MACHINE:X86
if errorlevel 1 exit /b %errorlevel%
build\verify_lobby_avatars.exe
exit /b %errorlevel%
