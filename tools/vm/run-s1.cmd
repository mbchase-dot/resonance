@echo off
rem Spike S1, run 3. For the Resonance-Test VM ONLY. Must run as administrator.
rem   run-s1.cmd            the whole test (about 3 minutes); log: s1-log.txt next to this file
rem   run-s1.cmd cleanup    only finish the cleanup of an interrupted run
rem Needs s1tool.exe, ResonanceS1Apo.dll and run-s1-user.cmd next to it. s1tool does the work:
rem it refuses to run outside a VM, changes FxProperties of the one device named here, and
rem puts everything back even if a step fails. See docs/spikes/S1-apo.md, "Run 3 plan".
setlocal
cd /d "%~dp0"
set "OUTPUT_DEVICE=CABLE Input"
set "INPUT_DEVICE=CABLE Output"
set "WORK=C:\ResonanceS1-run3"
set "LOG=%~dp0s1-log.txt"
net session >nul 2>&1
if errorlevel 1 goto need_admin
if not exist "%~dp0s1tool.exe" goto missing
if not exist "%~dp0ResonanceS1Apo.dll" goto missing
if not exist "%~dp0run-s1-user.cmd" goto missing

rem First, before anything is written: is this a test VM?
"%~dp0s1tool.exe" vmcheck
if errorlevel 1 goto not_a_vm

rem A local folder, because an ordinary user may not see the shared folder this came from.
if not exist "%WORK%" mkdir "%WORK%"
copy /y "%~dp0s1tool.exe" "%WORK%\" >nul
if errorlevel 1 goto cannot_copy
copy /y "%~dp0ResonanceS1Apo.dll" "%WORK%\" >nul
if errorlevel 1 goto cannot_copy
copy /y "%~dp0run-s1-user.cmd" "%WORK%\" >nul
if errorlevel 1 goto cannot_copy

echo Resonance spike S1, run 3 > "%LOG%"
echo %DATE% %TIME% >> "%LOG%"
ver >> "%LOG%"
certutil -hashfile "%WORK%\ResonanceS1Apo.dll" SHA256 >> "%LOG%" 2>&1
certutil -hashfile "%WORK%\s1tool.exe" SHA256 >> "%LOG%" 2>&1

rem Whatever an earlier, interrupted run (or runs 1 and 2) left behind.
echo. >> "%LOG%" & echo ##### cleanup before the run >> "%LOG%"
"%WORK%\s1tool.exe" cleanup "%OUTPUT_DEVICE%" --yes >> "%LOG%" 2>&1
set RC=%ERRORLEVEL%
if not "%RC%"=="0" goto end
if /i "%~1"=="cleanup" goto end

echo. >> "%LOG%" & echo ##### tool self-test and devices >> "%LOG%"
"%WORK%\s1tool.exe" selftest >> "%LOG%" 2>&1
set RC=%ERRORLEVEL%
if not "%RC%"=="0" goto end
"%WORK%\s1tool.exe" list >> "%LOG%" 2>&1

echo.
echo Optional second proof: before you press a key here, double-click
echo     %WORK%\run-s1-user.cmd
echo in Explorer (NOT as administrator). It waits for the test and reads along.
pause

echo Running, about 3 minutes. Do not close this window.
echo. >> "%LOG%" & echo ##### run 3 >> "%LOG%"
"%WORK%\s1tool.exe" run3 "%OUTPUT_DEVICE%" "%INPUT_DEVICE%" --yes >> "%LOG%" 2>&1
set RC=%ERRORLEVEL%
echo run3 exit code %RC% >> "%LOG%"

rem Normally there is nothing left to do. If s1tool itself crashed, this puts everything back.
echo. >> "%LOG%" & echo ##### cleanup after the run >> "%LOG%"
"%WORK%\s1tool.exe" cleanup "%OUTPUT_DEVICE%" --yes >> "%LOG%" 2>&1
if errorlevel 1 set RC=3

echo. >> "%LOG%" & echo ##### audio engine crashes and blocked DLLs in the last 15 minutes >> "%LOG%"
wevtutil qe Application /rd:true /c:20 /f:text "/q:*[System[Provider[@Name='Application Error'] and TimeCreated[timediff(@SystemTime) <= 900000]]]" >> "%LOG%" 2>&1
wevtutil qe Microsoft-Windows-CodeIntegrity/Operational /rd:true /c:20 /f:text "/q:*[System[TimeCreated[timediff(@SystemTime) <= 900000]]]" >> "%LOG%" 2>&1

echo. >> "%LOG%" & echo ##### run-s1-user.cmd, if it was started by hand >> "%LOG%"
if exist "%WORK%\s1-user-log.txt" type "%WORK%\s1-user-log.txt" >> "%LOG%"
if not exist "%WORK%\s1-user-log.txt" echo not started >> "%LOG%"

:end
if "%RC%"=="3" goto not_clean
del /q "%WORK%\s1tool.exe" "%WORK%\ResonanceS1Apo.dll" "%WORK%\run-s1-user.cmd" "%WORK%\s1-user-log.txt" 2>nul
rmdir "%WORK%" 2>nul
goto done
:not_clean
echo NOT EVERYTHING WAS PUT BACK. Run: run-s1.cmd cleanup   or roll the VM back to its snapshot.
:done
echo Done, code %RC%. 0: all steps ran and everything is back. 1: refused, nothing changed.
echo 2: a step could not run, everything is back. 3: cleanup failed.
echo Results: %LOG%
exit /b %RC%

:need_admin
echo Run this as administrator.
exit /b 1
:missing
echo s1tool.exe, ResonanceS1Apo.dll and run-s1-user.cmd must be next to this file.
exit /b 1
:not_a_vm
echo Not a test VM. Nothing was changed.
exit /b 1
:cannot_copy
echo Cannot write to %WORK%. No audio setting was changed.
exit /b 1
