@echo off
setlocal

set MSBUILD="C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"
set VSINSTALLDIR="C:\Program Files\Microsoft Visual Studio\2022\Community"
set OPENSSL_DIR="C:\OpenSSL-Win64"
set PROJECT_DIR="G:\WorkSpace\ChireNat"

echo ========================================
echo Building ChireNat Server with VS2022...
echo ========================================

if not exist %MSBUILD% (
    echo Error: MSBuild not found at %MSBUILD%
    echo Please install Visual Studio 2022 with C++ development tools.
    pause
    exit /b 1
)

if not exist %OPENSSL_DIR%\lib\VC\x64\MD\libssl.lib (
    echo Error: OpenSSL development libraries not found at %OPENSSL_DIR%
    echo Please install Win64 OpenSSL Development Version from https://slproweb.com/products/Win32OpenSSL.html
    pause
    exit /b 1
)

call "%VSINSTALLDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1

set LIB_PATHS=/LIBPATH:%OPENSSL_DIR%\lib\VC\x64\MD
if exist %PROJECT_DIR%\lib (
    set LIB_PATHS=%LIB_PATHS% /LIBPATH:%PROJECT_DIR%\lib
)

if not exist %PROJECT_DIR%\bin mkdir %PROJECT_DIR%\bin

echo Compiling with cl.exe...
cl /EHsc /std:c++17 /W3 /O2 ^
    /I%OPENSSL_DIR%\include ^
    /I%PROJECT_DIR%\include ^
    /link %LIB_PATHS% ^
    libssl.lib libcrypto.lib ws2_32.lib crypt32.lib ^
    /OUT:%PROJECT_DIR%\bin\nat_server.exe ^
    %PROJECT_DIR%\src\server\nat_server.cpp

if errorlevel 1 (
    echo Compilation failed!
    pause
    exit /b 1
)

echo ========================================
echo Compilation successful!
echo ========================================
echo Server binary: %PROJECT_DIR%\bin\nat_server.exe
echo.
echo Usage:
echo   nat_server.exe [config.ini]
echo.
pause
