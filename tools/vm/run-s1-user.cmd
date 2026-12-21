@echo off
rem Spike S1, optional second proof for the shared-memory question. Start it by double-click,
rem NOT as administrator, before continuing run-s1.cmd: a process started this way is an
rem ordinary user process without any help from the test tool. It waits up to 10 minutes for
rem the test APO's section, then opens it, reads the counters twice and writes a value.
cd /d "%~dp0"
net session >nul 2>&1 && (echo Start this WITHOUT administrator rights. & pause & exit /b 1)
echo %DATE% %TIME% > s1-user-log.txt
echo Waiting for the test to start...
s1tool.exe userread --wait 600 --mailbox 2 --out s1-user-log.txt
echo exit code %ERRORLEVEL% >> s1-user-log.txt
echo Done. You can close this window.
pause
