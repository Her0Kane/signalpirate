@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo Failed to initialize Visual Studio x64 environment.
    exit /b 1
)

rem App icon and other resources (signalpirate.rc -> signalpirate.res)
rc /nologo /i "%~dp0." /fo "%~dp0signalpirate.res" "%~dp0signalpirate.rc"
if errorlevel 1 exit /b 1

cl /nologo /W3 /O2 /DUNICODE /D_UNICODE "%~dp0wabm.c" "%~dp0signalpirate.res" /Fe:"%~dp0SignalPirate.exe" ^
   ole32.lib runtimeobject.lib user32.lib gdi32.lib shell32.lib ^
   comctl32.lib propsys.lib psapi.lib dwmapi.lib advapi32.lib /link /SUBSYSTEM:WINDOWS

if errorlevel 1 exit /b 1
echo Built "%~dp0SignalPirate.exe" successfully.
