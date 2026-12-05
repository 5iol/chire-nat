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

if not exist "%ProjectDir%\bin" mkdir "%ProjectDir%\bin"

echo ========================================
echo Compiling nat_server.exe...
echo ========================================

cd /d "%ProjectDir%\src\server"

echo Debug: Current directory = %CD%
echo Debug: Source file exists = 
if exist nat_server.cpp (echo YES) else (echo NO)
echo Debug: Running cl.exe...

cl.exe nat_server.cpp /EHsc /std:c++17 /W3 /O2 /I"%OpenSSLPath%\include" /I"%ProjectDir%\include" /link /LIBPATH:"%OpenSSLPath%\lib\VC\x64\MD" libssl.lib libcrypto.lib ws2_32.lib crypt32.lib /OUT:"%ProjectDir%\bin\nat_server.exe"

echo Debug: cl.exe exit code = %ERRORLEVEL%

if errorlevel 1 (
    echo.
    echo SERVER COMPILATION FAILED!
    exit /b 1
)

echo.
echo ========================================
echo SERVER COMPILATION SUCCESS!
echo Output: %ProjectDir%\bin\nat_server.exe
echo ========================================

endlocal
exit /b 0
