# Compile server with proper VS environment
$ErrorActionPreference = "Continue"

# Set VS environment
$vsPath = "C:\Program Files\Microsoft Visual Studio\2022\Community"
$msvcPath = "$vsPath\VC\Tools\MSVC\14.44.35207"
$sdkPath = "C:\Program Files (x86)\Windows Kits\10"
$sdkVersion = "10.0.22621.0"
$opensslPath = "C:\OpenSSL-Win64"
$projectDir = "G:\WorkSpace\ChireNat"

# Set paths
$env:PATH = "$msvcPath\bin\Hostx64\x64;$sdkPath\Bin\$sdkVersion\x64;$opensslPath\bin;$env:PATH"
$env:INCLUDE = "$msvcPath\include;$sdkPath\Include\$sdkVersion\ucrt;$sdkPath\Include\$sdkVersion\um;$sdkPath\Include\$sdkVersion\shared"
$env:LIB = "$msvcPath\lib\x64;$sdkPath\Lib\$sdkVersion\ucrt\x64;$sdkPath\Lib\$sdkVersion\um\x64;$opensslPath\lib\VC\x64\MD"

Write-Host "PATH: $env:PATH"
Write-Host "INCLUDE: $env:INCLUDE"
Write-Host "LIB: $env:LIB"

# Create bin directory
if (!(Test-Path "$projectDir\bin")) {
    New-Item -ItemType Directory -Path "$projectDir\bin" -Force
}

# Compile
Write-Host "`nCompiling nat_server.exe..."
Set-Location "$projectDir\src\server"

& cl.exe /EHsc /std:c++17 /W3 /O2 `
    /I"$opensslPath\include" `
    /I"$projectDir\include" `
    /link `
    /LIBPATH:"$opensslPath\lib\VC\x64\MD" `
    libssl.lib libcrypto.lib ws2_32.lib crypt32.lib `
    /OUT:"$projectDir\bin\nat_server.exe" `
    nat_server.cpp

if ($LASTEXITCODE -eq 0) {
    Write-Host "`nServer compilation SUCCESS!"
} else {
    Write-Host "`nServer compilation FAILED with exit code $LASTEXITCODE"
}

exit $LASTEXITCODE
