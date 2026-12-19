@echo off
echo Stopping Braille server...

REM Kill anything using port 5000
for /f "tokens=5" %%a in ('netstat -aon ^| findstr ":5000 "') do (
    taskkill /F /PID %%a >nul 2>&1
)

REM Also kill any stray python processes just in case
taskkill /F /IM python.exe /T >nul 2>&1

echo Done. Waiting for port to release...
timeout /t 4 >nul
