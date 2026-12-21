@echo off
rem Spike S1, optional second proof for the shared-memory question. Start it by double-click,
rem NOT as administrator, before continuing run-s1.cmd: a process started this way is an
rem ordinary user process without any help from the test tool. It waits up to 10 minutes for
rem the test APO's section, then opens it, reads the counters twice and writes a value.
rem "run-s1-user.cmd nopause" does not wait for a key at the end.
setlocal DisableDelayedExpansion
set "ERRORLEVEL="
set "HERE=%~dp0"
set "NOPAUSE="
if /i "%~1"=="nopause" set "NOPAUSE=1"
rem run-s1.cmd made this file; nothing else in the folder can be written without administrator rights.
set "USER_LOG=%HERE%s1-user-log.txt"
rem Not in the folder itself: run-s1.cmd could not delete it while this window is open.
cd /d "%SystemRoot%"
set "RC=1"
net session >nul 2>&1
if "%ERRORLEVEL%"=="0" goto is_admin
echo %DATE% %TIME% > "%USER_LOG%"
echo Waiting for the test to start...
"%HERE%s1tool.exe" userread --wait 600 --mailbox 2 --out "%USER_LOG%"
set "RC=%ERRORLEVEL%"
echo exit code %RC% >> "%USER_LOG%"
echo.
if "%RC%"=="0" echo PASS. You can close this window.
if not "%RC%"=="0" echo NOT PASSED, code %RC%: see the RESULT lines above. You can close this window.
goto finish
:is_admin
echo Start this WITHOUT administrator rights: double-click it.
:finish
rem One line, because run-s1.cmd may delete this file while the window waits.
if not defined NOPAUSE (pause & exit /b %RC%) else exit /b %RC%
