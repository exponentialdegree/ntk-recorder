@echo off
setlocal
pushd "%~dp0"
if not defined VSCMD_ARG_TGT_ARCH (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if not exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
    echo Visual Studio with the Windows C++ build workload is needed to build the app.
    exit /b 1
  )
  for /f "usebackq delims=" %%V in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%V\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
)
if /I not "%VSCMD_ARG_TGT_ARCH%"=="x64" (
  echo Run this build from the x64 MSVC toolchain.
  exit /b 1
)
if not exist build mkdir build || exit /b 1
cl /nologo /W4 /std:c++17 /permissive- /O2 /MT /EHsc /Fo"build\core_test.obj" /Fe"build\core_test.exe" core_test.cpp || exit /b 1
build\core_test.exe || exit /b 1
cl /nologo /W4 /std:c++17 /permissive- /O2 /MT /EHsc /Fo"build\voice_first_test.obj" /Fe"build\voice_first_test.exe" voice_first_test.cpp || exit /b 1
build\voice_first_test.exe || exit /b 1
cl /nologo /W4 /std:c++17 /permissive- /O2 /MT /EHsc /Fo"build\speech_cleanup_test.obj" /Fe"build\speech_cleanup_test.exe" speech_cleanup_test.cpp || exit /b 1
build\speech_cleanup_test.exe || exit /b 1
cl /nologo /W4 /std:c++17 /permissive- /O2 /MT /EHsc /Fo"build\input_pause_test.obj" /Fe"build\input_pause_test.exe" input_pause_test.cpp || exit /b 1
build\input_pause_test.exe || exit /b 1
set "MP3_FLAGS="
set "MP3_LIB="
if not "%NTK_LAME_ENABLED%"=="0" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-lame.ps1" "%NTK_LAME_SOURCE%" || exit /b 1
  set "MP3_FLAGS=/DNTK_MP3_USE_LAME /Ibuild\lame-3.100\include"
  set "MP3_LIB=build\libmp3lame-static.lib"
)
cl /nologo /W4 /std:c++17 /permissive- /O2 /MT /EHsc /Fo"build\mp3_export_test.obj" /Fe"build\mp3_export_test.exe" %MP3_FLAGS% mp3_export_test.cpp ole32.lib %MP3_LIB% || exit /b 1
if "%GITHUB_ACTIONS%"=="true" if defined MP3_LIB powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0smoke-mp3.ps1" || exit /b 1
rc /nologo /fo "build\app.res" app.rc || exit /b 1
cl /nologo /W4 /std:c++17 /permissive- /O2 /MT /EHsc /DUNICODE /D_UNICODE /Fo"build\recorder.obj" /Fe"build\NTK Recorder Native.exe" %MP3_FLAGS% recorder.cpp build\app.res %MP3_LIB% /link /MACHINE:X64 /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
dumpbin /nologo /dependents "build\NTK Recorder Native.exe" > build\native-dependencies.txt || exit /b 1
popd
