@echo off
chcp 65001 >nul
setlocal

set "VSPath=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "OpenSSLPath=C:\OpenSSL-Win64"
set "ProjectDir=G:\WorkSpace\ChireNat"

REM Setup VS environment
call "%VSPath%\VC\Auxiliary\Build\vcvars64.bat"

if errorlevel 1 (
    echo Failed to setup VS environment
    exit /b 1
)

if not exist "%ProjectDir%\server" mkdir "%ProjectDir%\server"
if not exist "%ProjectDir%\client" mkdir "%ProjectDir%\client"

echo ========================================
echo Compiling nat_server.exe...
echo ========================================

cd /d "%ProjectDir%\src\server"

cl.exe nat_server.cpp /utf-8 /EHsc /std:c++17 /W3 /O2 /I"%OpenSSLPath%\include" /I"%ProjectDir%\include" /link /LIBPATH:"%OpenSSLPath%\lib\VC\x64\MD" libssl.lib libcrypto.lib ws2_32.lib crypt32.lib /OUT:"%ProjectDir%\server\nat_server.exe"

if errorlevel 1 (
    echo.
    echo SERVER COMPILATION FAILED!
    exit /b 1
)

echo SERVER COMPILATION SUCCESS!

echo.
echo ========================================
echo Compiling nat_client.exe...
echo ========================================

cd /d "%ProjectDir%\src\client"

cl.exe nat_client.cpp /utf-8 /EHsc /std:c++17 /W3 /O2 /I"%OpenSSLPath%\include" /I"%ProjectDir%\include" /link /LIBPATH:"%OpenSSLPath%\lib\VC\x64\MD" libssl.lib libcrypto.lib ws2_32.lib crypt32.lib shell32.lib user32.lib gdi32.lib /OUT:"%ProjectDir%\client\nat_client.exe"

if errorlevel 1 (
    echo.
    echo CLIENT COMPILATION FAILED!
    exit /b 1
)

echo CLIENT COMPILATION SUCCESS!

echo.
echo ========================================
echo ALL COMPILATION SUCCESS!
echo Server: %ProjectDir%\server\nat_server.exe
echo Client: %ProjectDir%\client\nat_client.exe
echo ========================================

endlocal
exit /b 0
