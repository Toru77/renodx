@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" x64
if errorlevel 1 exit /b 1

cl /nologo /std:c++20 /O2 /EHsc /W3 /Fe:"%~dp0wrv_replay.exe" /Fo:"%~dp0wrv_replay.obj" "%~dp0main.cpp" ^
  /link d3d11.lib dxgi.lib d3dcompiler.lib windowscodecs.lib ole32.lib
if errorlevel 1 exit /b 1

echo Built %~dp0wrv_replay.exe
exit /b 0
