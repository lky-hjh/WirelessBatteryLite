@echo off
rem Builds WirelessBatteryLite.exe with the Visual Studio C++ toolchain (MSVC, x64).
rem Needs the "Desktop development with C++" workload. The toolset and the Windows SDK are located on
rem disk (vswhere + the Tools\MSVC and Windows Kits folders); the tools are called by full path, so no
rem vcvars64.bat is needed.
setlocal enabledelayedexpansion
cd /d "%~dp0"
rem Start from an empty object directory: a .cpp that was removed or renamed leaves an .obj behind,
rem and the link step below takes every build\obj\*.obj.
if exist build\obj rmdir /s /q build\obj
if not exist build\obj mkdir build\obj
set "PF86=%ProgramFiles(x86)%"

set "VSWHERE=!PF86!\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "!VSWHERE!" (echo vswhere.exe not found: install the Visual Studio C++ toolchain & exit /b 1)
set VS=
for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
if not defined VS (echo Visual Studio C++ toolchain not found & exit /b 1)

set "KITSDIR=!PF86!\Windows Kits\10"
set MSVC=
for /f "delims=" %%d in ('dir /b /ad /on "!VS!\VC\Tools\MSVC"') do set MSVC=%%d
set SDKVER=
for /f "delims=" %%d in ('dir /b /ad /on "!KITSDIR!\Include"') do set SDKVER=%%d
if not defined MSVC (echo MSVC toolset not found & exit /b 1)
if not defined SDKVER (echo Windows SDK not found under !KITSDIR!\Include & exit /b 1)

set "TOOLBIN=!VS!\VC\Tools\MSVC\!MSVC!"
set "SDKBIN=!KITSDIR!\bin\!SDKVER!\x64"
set "SDKINC=!KITSDIR!\Include\!SDKVER!"
set "SDKLIB=!KITSDIR!\Lib\!SDKVER!"
set "CLEXE=!TOOLBIN!\bin\Hostx64\x64\cl.exe"
set "LINKEXE=!TOOLBIN!\bin\Hostx64\x64\link.exe"
set "INCLUDE=!TOOLBIN!\include;!SDKINC!\ucrt;!SDKINC!\um;!SDKINC!\shared;!SDKINC!\winrt"
set "LIB=!TOOLBIN!\lib\x64;!SDKLIB!\ucrt\x64;!SDKLIB!\um\x64"
echo Using !TOOLBIN! and Windows SDK !SDKVER!

"!SDKBIN!\rc.exe" /nologo /fo build\app.res res\app.rc || exit /b 1

set CXXFLAGS=/nologo /std:c++17 /O1 /MT /EHsc /W3 /utf-8 /Gy /Gw /DNOMINMAX /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /Fobuild\obj\/

"!CLEXE!" %CXXFLAGS% /c src\*.cpp src\drivers\*.cpp || exit /b 1

"!LINKEXE!" /nologo /out:WirelessBatteryLite.exe /subsystem:windows /machine:x64 /opt:ref /opt:icf ^
    build\obj\*.obj build\app.res user32.lib gdi32.lib shell32.lib hid.lib setupapi.lib cfgmgr32.lib ole32.lib oleaut32.lib comctl32.lib advapi32.lib || exit /b 1

echo Built WirelessBatteryLite.exe
