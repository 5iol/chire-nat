@echo off
cd /d "G:\WorkSpace\ChireNat"
mkdir bin 2>NUL
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"

set OPENSSL_DIR=C:\OpenSSL-Win64

echo Using OpenSSL from %OPENSSL_DIR%

set INCLUDE=%INCLUDE%;%OPENSSL_DIR%\include;G:\WorkSpace\ChireNat\include
set LIB=%LIB%;%OPENSSL_DIR%\lib\VC\x64\MD;G:\WorkSpace\ChireNat\lib

echo Compiling Server...
cl /EHsc /std:c++17 /W3 /O2 src\server\nat_server.cpp /link libssl.lib libcrypto.lib ws2_32.lib crypt32.lib /OUT:bin\nat_server.exe