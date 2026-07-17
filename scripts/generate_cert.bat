@echo off
echo Generating self-signed SSL certificate and private key...

set OPENSSL_BIN="G:\WorkSpace\openssl-win64\bin\openssl.exe"

if not exist "certs" mkdir certs

%OPENSSL_BIN% req -newkey rsa:2048 -nodes -keyout certs/server.key -x509 -days 3650 -out certs/server.crt -subj "/CN=chirenat.local"

echo.
echo Certificate generated successfully!
echo - certs/server.key (Private key)
echo - certs/server.crt (Certificate)