@echo off
set PATH=C:\Program Files\Git\usr\bin;C:\Program Files (x86)\Dev-Cpp\MinGW32\bin;%PATH%
cd /d "G:\WorkSpace\ChireNat\openssl-OpenSSL_1_1_1"
perl Configure mingw --prefix="G:\WorkSpace\ChireNat\openssl-install" no-shared > config_output.txt 2>&1
echo Configure done with errorlevel %ERRORLEVEL%
