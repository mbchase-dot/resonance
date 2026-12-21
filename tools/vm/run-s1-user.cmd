@echo off
rem Spike S1 shared-memory check from a normal (not elevated) user: run while the APO is
rem attached. run-s1.cmd starts it with a basic-user token (runas /trustlevel). Appends to s1-user-log.txt.
cd /d "%~dp0"
net session >nul 2>&1 && (echo Run this WITHOUT administrator rights. & exit /b 1)
echo %DATE% %TIME% standard user >> s1-user-log.txt
s1tool.exe status >> s1-user-log.txt 2>&1
