@echo off
setlocal

set DIST=G:\WorkSpace\ChireNat\dist

echo ========================================
echo Packaging ChireNat...
echo ========================================

if not exist "%DIST%\server" mkdir "%DIST%\server"
if not exist "%DIST%\client" mkdir "%DIST%\client"

echo Copying server files...
copy /Y "G:\WorkSpace\ChireNat\server\nat_server.exe" "%DIST%\server\"
copy /Y "G:\WorkSpace\ChireNat\server\config.ini" "%DIST%\server\"

echo Copying client files...
copy /Y "G:\WorkSpace\ChireNat\client\nat_client.exe" "%DIST%\client\"
copy /Y "G:\WorkSpace\ChireNat\client\config.ini" "%DIST%\client\"

echo ========================================
echo Packaging complete!
echo ========================================
echo Output directory: %DIST%
echo.
echo Server files:
dir "%DIST%\server\"
echo.
echo Client files:
dir "%DIST%\client\"
echo.
pause
