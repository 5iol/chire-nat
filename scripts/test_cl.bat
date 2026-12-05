@echo off
set VSPath=C:\Program Files\Microsoft Visual Studio\2022\Community
call "%VSPath%\VC\Auxiliary\Build\vcvars64.bat"
cd /d G:\WorkSpace\ChireNat
cl /EHsc /std:c++17 test_compile.cpp
