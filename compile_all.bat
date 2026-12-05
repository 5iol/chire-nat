@echo off
set VS_PATH=C:\Program Files\Microsoft Visual Studio\2022\Community
set MSVC_PATH=%VS_PATH%\VC\Tools\MSVC\14.44.35207
set SDK_PATH=C:\Program Files (x86)\Windows Kits\10
set SDK_VERSION=10.0.22621.0
set OPENSSL_PATH=C:\OpenSSL-Win64
set PROJECT_DIR=G:\WorkSpace\ChireNat

set PATH=%MSVC_PATH%\bin\Hostx64\x64;%SDK_PATH%\Bin\%SDK_VERSION%\x64;%OPENSSL_PATH%\bin;%PATH%
set INCLUDE=%MSVC_PATH%\include;%SDK_PATH%\Include\%SDK_VERSION%\ucrt;%SDK_PATH%\Include\%SDK_VERSION%\um;%SDK_PATH%\Include\%SDK_VERSION%\shared;%PROJECT_DIR%\include;%OPENSSL_PATH%\include
set LIB=%MSVC_PATH%\lib\x64;%SDK_PATH%\Lib\%SDK_VERSION%\ucrt\x64;%SDK_PATH%\Lib\%SDK_VERSION%\um\x64;%OPENSSL_PATH%\lib\VC\x64\MD

if not exist "%PROJECT_DIR%\bin" mkdir "%PROJECT_DIR%\bin"

echo Compiling server...
cd /d "%PROJECT_DIR%\src\server"
cl /EHsc /std:c++17 /W3 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS ^
    /I"%OPENSSL_PATH%\include" ^
    /I"%PROJECT_DIR%\include" ^
    /link ^
    /LIBPATH:"%OPENSSL_PATH%\lib\VC\x64\MD" ^
    libssl.lib libcrypto.lib ws2_32.lib crypt32.lib ^
    /OUT:"%PROJECT_DIR%\bin\nat_server.exe" ^
    "nat_server.cpp"

if %ERRORLEVEL% neq 0 (
    echo Server compilation FAILED
    exit /b %ERRORLEVEL%
)
echo Server compilation SUCCESS

echo.
echo Compiling client...
cd /d "%PROJECT_DIR%\src\client"
cl /EHsc /std:c++17 /W3 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS ^
    /I"%OPENSSL_PATH%\include" ^
    /I"%PROJECT_DIR%\include" ^
    /link ^
    /LIBPATH:"%OPENSSL_PATH%\lib\VC\x64\MD" ^
    libssl.lib libcrypto.lib ws2_32.lib crypt32.lib user32.lib shell32.lib ^
    /OUT:"%PROJECT_DIR%\bin\nat_client.exe" ^
    "nat_client.cpp"

if %ERRORLEVEL% neq 0 (
    echo Client compilation FAILED
    exit /b %ERRORLEVEL%
)
echo Client compilation SUCCESS

echo.
echo Copying files...
copy /y "%PROJECT_DIR%\bin\nat_server.exe" "%PROJECT_DIR%\server\nat_server.exe"
copy /y "%PROJECT_DIR%\bin\nat_client.exe" "%PROJECT_DIR%\client\nat_client.exe"

echo.
echo Build completed!
