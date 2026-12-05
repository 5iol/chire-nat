@echo off
echo ========================================
echo ChireNat Web Admin Server
echo ========================================
echo.

cd /d "%~dp0web"

echo Starting web server...
echo.
python server.py