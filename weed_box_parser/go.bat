@echo off
setlocal
cd /d "%~dp0"
if /i "%~1"=="bridge" goto bridge
if not defined OpenCV_DIR set "OpenCV_DIR=%~dp0..\..\..\libraryCPP\opencv\build"
set "PATH=%OpenCV_DIR%\x64\vc16\bin;%PATH%"
cmake -S . -B build-camera -G "Visual Studio 17 2022" -A x64 -DBUILD_WEED_CAMERA=ON "-DOpenCV_DIR=%OpenCV_DIR%" || goto error
cmake --build build-camera --config Release --target weed_camera --parallel || goto error
".\build-camera\Release\weed_camera.exe" %*
if errorlevel 1 goto error
exit /b 0
:bridge
cmake -S . -B build || goto error
cmake --build build --config Debug --target weed_box_parser || goto error
".\build\Debug\weed_box_parser.exe"
if errorlevel 1 goto error
exit /b 0
:error
pause
exit /b 1
