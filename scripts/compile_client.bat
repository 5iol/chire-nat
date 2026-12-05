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
echo Compiling nat_client.exe...
echo ========================================

cd /d "%ProjectDir%\src\client"

echo Debug: Current directory = %CD%
echo Debug: Source file exists = 
if exist nat_client.cpp (echo YES) else (echo NO)
echo Debug: Running cl.exe...

cl.exe nat_client.cpp /EHsc /std:c++17 /W3 /O2 /I"%OpenSSLPath%\include" /I"%ProjectDir%\include" /link /LIBPATH:"%OpenSSLPath%\lib\VC\x64\MD" libssl.lib libcrypto.lib ws2_32.lib crypt32.lib user32.lib shell32.lib /OUT:"%ProjectDir%\bin\nat_client.exe"

echo Debug: cl.exe exit code = %ERRORLEVEL%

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
