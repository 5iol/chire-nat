@echo off
echo ========================================
echo ChireNat Backend API Server
echo ========================================
echo.

cd /d "%~dp0backend"

if not exist ".env" (
    copy ".env.example" ".env"
    echo Created .env file. Please configure it before first run.
    echo.
)

echo Installing dependencies...
pip install -r requirements.txt

echo.
echo Starting API server...
echo.
python run.py