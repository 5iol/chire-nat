# Set up VS environment and compile client
$VsInstallDir = "C:\Program Files\Microsoft Visual Studio\2022\Community"
$SdkVersion = "10.0.22621.0"
$VcVersion = "14.44.35207"

$clPath = "$VsInstallDir\VC\Tools\MSVC\$VcVersion\bin\Hostx64\x64"
$env:Path = "$clPath;$VsInstallDir\Common7\IDE;C:\Program Files (x86)\Windows Kits\10\Bin\$SdkVersion\x64;$VsInstallDir\Common7\Tools;C:\Program Files (x86)\Windows Kits\10\Bin\x64;$env:Path"

$ProjectDir = "G:\WorkSpace\ChireNat"
$env:INCLUDE = "C:\OpenSSL-Win64\include;$ProjectDir\include;$VsInstallDir\VC\Tools\MSVC\$VcVersion\include;C:\Program Files (x86)\Windows Kits\10\Include\$SdkVersion\ucrt;C:\Program Files (x86)\Windows Kits\10\Include\$SdkVersion\shared;C:\Program Files (x86)\Windows Kits\10\Include\$SdkVersion\um"

$env:LIB = "C:\OpenSSL-Win64\lib\VC\x64\MD;$VsInstallDir\VC\Tools\MSVC\$VcVersion\lib\x64;C:\Program Files (x86)\Windows Kits\10\Lib\$SdkVersion\ucrt\x64;C:\Program Files (x86)\Windows Kits\10\Lib\$SdkVersion\um\x64"

Set-Location "G:\WorkSpace\ChireNat"

if (!(Test-Path "bin")) {
    New-Item -ItemType Directory -Path "bin" | Out-Null
}

Write-Host "Compiling client..."
& cl.exe /EHsc /std:c++17 /W3 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS "src\client\nat_client.cpp" /link libssl.lib libcrypto.lib ws2_32.lib crypt32.lib user32.lib shell32.lib "/OUT:bin\nat_client.exe"
Write-Host "Exit code: $LASTEXITCODE"
