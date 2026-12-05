$env:PATH = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64;" + $env:PATH
$msvcLib = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.44.35207\lib\x64"
$sdkRoot = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.22621.0"
$sdkUM = Join-Path $sdkRoot "um\x64"
$sdkUCrt = Join-Path $sdkRoot "ucrt\x64"
Set-Location "G:\WorkSpace\ChireNat"
if (-not (Test-Path "bin")) { New-Item -ItemType Directory -Path "bin" | Out-Null }
Write-Host "SDK UM path: $sdkUM"
Write-Host "SDK UM exists: $(Test-Path $sdkUM)"
Write-Host "ws2_32.lib in um/x64: $(Test-Path (Join-Path $sdkUM "ws2_32.lib"))"
Write-Host ""
Write-Host "Linking nat_server.exe..."
& link.exe /OUT:bin\nat_server.exe `
    /LIBPATH:"C:\OpenSSL-Win64\lib\VC\x64\MD" `
    /LIBPATH:$msvcLib `
    /LIBPATH:$sdkUM `
    /LIBPATH:$sdkUCrt `
    libssl.lib libcrypto.lib ws2_32.lib crypt32.lib kernel32.lib user32.lib gdi32.lib advapi32.lib shell32.lib `
    nat_server.obj
Write-Host "Exit code: $LASTEXITCODE"
if (Test-Path "bin\nat_server.exe") {
    Write-Host "SUCCESS: bin\nat_server.exe created"
    Get-Item "bin\nat_server.exe" | Select-Object Length, LastWriteTime
} else {
    Write-Host "FAILED: exe not created"
}