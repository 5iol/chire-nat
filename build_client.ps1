$env:PATH = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64;" + $env:PATH
$msvcInc = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.44.35207\include"
$sdkInc = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.22621.0"
Set-Location "G:\WorkSpace\ChireNat"
if (-not (Test-Path "bin")) { New-Item -ItemType Directory -Path "bin" | Out-Null }

Write-Host "Compiling nat_client.cpp..."
& cl.exe /EHsc /std:c++17 /O2 `
    /I"C:\OpenSSL-Win64\include" `
    /I"G:\WorkSpace\ChireNat\include" `
    /I$msvcInc `
    /I"$sdkInc\um" `
    /I"$sdkInc\shared" `
    /I"$sdkInc\ucrt" `
    /c src\client\nat_client.cpp `
    /Fobin\nat_client.obj
Write-Host "Compile exit: $LASTEXITCODE"

if ($LASTEXITCODE -eq 0) {
    Write-Host "Linking nat_client.exe..."
    $msvcLib = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.44.35207\lib\x64"
    $sdkUM = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.22621.0\um\x64"
    $sdkUCrt = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.22621.0\ucrt\x64"
    & link.exe /OUT:bin\nat_client.exe `
        /LIBPATH:"C:\OpenSSL-Win64\lib\VC\x64\MD" `
        /LIBPATH:$msvcLib `
        /LIBPATH:$sdkUM `
        /LIBPATH:$sdkUCrt `
        libssl.lib libcrypto.lib ws2_32.lib crypt32.lib kernel32.lib user32.lib gdi32.lib advapi32.lib shell32.lib comctl32.lib `
        bin\nat_client.obj
    Write-Host "Link exit: $LASTEXITCODE"
    if (Test-Path "bin\nat_client.exe") {
        Write-Host "SUCCESS: bin\nat_client.exe created"
        Get-Item "bin\nat_client.exe" | Select-Object Length, LastWriteTime
    } else {
        Write-Host "FAILED: exe not created"
    }
}