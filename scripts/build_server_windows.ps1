# ChireNat 服务端编译脚本（Windows PowerShell）

$ErrorActionPreference = "Stop"

$VSPath = "C:\Program Files\Microsoft Visual Studio\2022\Community"
$MSVCPath = "$VSPath\VC\Tools\MSVC\14.44.35207"
$SDKVersion = "10.0.22621.0"
$SDKInclude = "C:\Program Files (x86)\Windows Kits\10\Include\$SDKVersion"
$SDKLib = "C:\Program Files (x86)\Windows Kits\10\Lib\$SDKVersion"
$OpenSSLPath = "C:\OpenSSL-Win64"
$ProjectDir = "G:\WorkSpace\ChireNat"

Write-Host "========================================"
Write-Host "Building ChireNat Server with VS2022..."
Write-Host "========================================"

# 检查必要的路径
$clPath = "$MSVCPath\bin\Hostx64\x64\cl.exe"
if (-not (Test-Path $clPath)) {
    Write-Host "Error: cl.exe not found at $clPath"
    exit 1
}

if (-not (Test-Path "$OpenSSLPath\lib\VC\x64\MD\libssl.lib")) {
    Write-Host "Error: OpenSSL libraries not found"
    exit 1
}

# 设置 PATH
$env:PATH = "$MSVCPath\bin\Hostx64\x64;$MSVCPath\bin;$env:PATH"

# 创建输出目录
if (-not (Test-Path "$ProjectDir\bin")) {
    New-Item -ItemType Directory -Path "$ProjectDir\bin" | Out-Null
}

# 编译
Write-Host "Compiling nat_server.cpp..."
Write-Host "Source: $ProjectDir\src\server\nat_server.cpp"

$arguments = @(
    "/EHsc", "/std:c++17", "/W3", "/O2",
    "/I$MSVCPath\include",
    "/I$SDKInclude\ucrt",
    "/I$SDKInclude\um",
    "/I$SDKInclude\shared",
    "/I$OpenSSLPath\include",
    "/I$ProjectDir\include",
    "/link",
    "/LIBPATH:$MSVCPath\lib\x64",
    "/LIBPATH:$SDKLib\ucrt\x64",
    "/LIBPATH:$SDKLib\um\x64",
    "/LIBPATH:$OpenSSLPath\lib\VC\x64\MD",
    "libssl.lib", "libcrypto.lib", "ws2_32.lib", "crypt32.lib",
    "/OUT:$ProjectDir\bin\nat_server.exe",
    "$ProjectDir\src\server\nat_server.cpp"
)

& cl $arguments

if ($LASTEXITCODE -eq 0) {
    Write-Host "========================================"
    Write-Host "Compilation successful!"
    Write-Host "========================================"
    Write-Host "Server binary: $ProjectDir\bin\nat_server.exe"
} else {
    Write-Host "Compilation failed!"
    exit 1
}
