@echo off
setlocal

set "VSPath=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "OpenSSLPath=C:\OpenSSL-Win64"
set "ProjectDir=G:\WorkSpace\ChireNat"

call "%VSPath%\VC\Auxiliary\Build\vcvars64.bat"

if errorlevel 1 (
    echo Failed to setup VS environment
    exit /b 1
)

if not exist "%ProjectDir%\bin" mkdir "%ProjectDir%\bin"

echo ========================================
echo Compiling nat_client.exe...
echo ========================================

cd /d "%ProjectDir%"

cl /EHsc /std:c++17 /W3 /O2 /utf-8 /I"%OpenSSLPath%\include" /I"%ProjectDir%\include" src\client\nat_client.cpp /link /LIBPATH:"%OpenSSLPath%\lib\VC\x64\MD" libssl.lib libcrypto.lib ws2_32.lib crypt32.lib user32.lib shell32.lib /OUT:"%ProjectDir%\bin\nat_client.exe"

if errorlevel 1 (
    echo.
    echo CLIENT COMPILATION FAILED!
    exit /b 1
)

echo.
echo ========================================
echo CLIENT COMPILATION SUCCESS!
echo Output: %ProjectDir%\bin\nat_client.exe
echo ========================================

endlocal
exit /b 0
