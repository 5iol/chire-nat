@echo off
setlocal enabledelayedexpansion

set "VSPath=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "OpenSSLPath=C:\OpenSSL-Win64"
set "ProjectDir=G:\WorkSpace\ChireNat"

call "!VSPath!\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1

if not exist "!ProjectDir!\bin" mkdir "!ProjectDir!\bin"

echo Compiling nat_server.exe...
cl /EHsc /std:c++17 /W3 /O2 /I"!OpenSSLPath!\include" /I"!ProjectDir!\include" /link /LIBPATH:"!OpenSSLPath!\lib\VC\x64\MD" libssl.lib libcrypto.lib ws2_32.lib crypt32.lib /OUT:"!ProjectDir!\bin\nat_server.exe" "!ProjectDir!\src\server\nat_server.cpp"

if errorlevel 1 (
    echo Server compilation FAILED!
    exit /b 1
)

echo Server compilation SUCCESS!
exit /b 0
