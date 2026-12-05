@echo off

set VSPath=C:\Program Files\Microsoft Visual Studio\2022\Community

echo ========================================
echo Test cl compilation...
echo ========================================

call "%VSPath%\VC\Auxiliary\Build\vcvars64.bat"

cd /d C:\

echo Test 1: Simple compilation
cl /EHsc /std:c++17 temp_nat_server.cpp

echo.
echo Test 1 exit code: %errorlevel%

echo.
echo Test 2: With include path
cl /EHsc /std:c++17 /I"C:\OpenSSL-Win64\include" temp_nat_server.cpp

echo.
echo Test 2 exit code: %errorlevel%
