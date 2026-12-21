@echo off
rem Spike S1, run 3. For the Resonance-Test VM ONLY. Must run as administrator.
rem   run-s1.cmd            the whole test (about 3 minutes)
rem   run-s1.cmd cleanup    only finish the cleanup of an interrupted run
rem   ... nopause           either of them without waiting for a key, for use from a script
rem Needs s1tool.exe, ResonanceS1Apo.dll and run-s1-user.cmd next to it. s1tool does the work:
rem it refuses to run outside a VM, changes FxProperties of the one device named here, and
rem puts everything back even if a step fails. See docs/spikes/S1-apo.md, "Run 3 plan".
rem Next to this file: s1-log.txt (everything, only ever added to), s1-result.txt (the result).
rem Exit code: 0 all steps ran, 1 refused, 2 a step could not run; everything is back in all
rem three. 3 not everything was put back. The code does not say if the checks passed.
rem
rem Exit codes are compared with 0 as text: "if errorlevel 1" does not see negative ones, and
rem a crashed program returns a negative one.
setlocal DisableDelayedExpansion
set "ERRORLEVEL="
set "HERE=%~dp0"
set "OUTPUT_DEVICE=CABLE Input"
set "INPUT_DEVICE=CABLE Output"
set "WORK=C:\ResonanceS1-run3"
set "LOG=%HERE%s1-log.txt"
set "RESULT=%HERE%s1-result.txt"
set "TOOL=%HERE%s1tool.exe"
set "ONLY_CLEANUP="
set "NOPAUSE="
set "BAD_ARG="
set "RC=1"
:next_arg
if "%~1"=="" goto args_done
set "KNOWN="
if /i "%~1"=="cleanup" set "KNOWN=1" & set "ONLY_CLEANUP=1"
if /i "%~1"=="nopause" set "KNOWN=1" & set "NOPAUSE=1"
if not defined KNOWN set "BAD_ARG=1"
shift
goto next_arg
:args_done
if defined BAD_ARG goto usage
cd /d "%HERE%" 2>nul

net session >nul 2>&1
if not "%ERRORLEVEL%"=="0" goto need_admin
if not exist "%TOOL%" goto missing
if not exist "%HERE%ResonanceS1Apo.dll" goto missing
if not exist "%HERE%run-s1-user.cmd" goto missing

rem First, before anything is written: is this a test VM?
"%TOOL%" vmcheck
if not "%ERRORLEVEL%"=="0" goto not_a_vm

del /q "%RESULT%" 2>nul
echo ################ Resonance spike S1, run-s1.cmd %* >> "%LOG%"
echo %DATE% %TIME% >> "%LOG%"
ver >> "%LOG%"
if defined ONLY_CLEANUP goto only_cleanup

rem A local folder, because an ordinary user may not see the shared folder this came from.
rem Only administrators may write there; run-s1-user.cmd is run from it by an ordinary user.
echo ##### work folder >> "%LOG%"
"%TOOL%" workdir create "%WORK%" --log "%LOG%" --result "%RESULT%"
if not "%ERRORLEVEL%"=="0" goto refused
set "TOOL=%WORK%\s1tool.exe"
certutil -hashfile "%WORK%\ResonanceS1Apo.dll" SHA256 >> "%LOG%" 2>&1
certutil -hashfile "%WORK%\s1tool.exe" SHA256 >> "%LOG%" 2>&1

rem Whatever an earlier, interrupted run (or runs 1 and 2) left behind.
echo ##### cleanup before the run >> "%LOG%"
"%TOOL%" cleanup "%OUTPUT_DEVICE%" --yes --log "%LOG%" --result "%RESULT%" >nul
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto first_cleanup_failed
del /q "%RESULT%" 2>nul

echo ##### tool self-test and devices >> "%LOG%"
"%TOOL%" selftest --log "%LOG%"
if not "%ERRORLEVEL%"=="0" goto selftest_failed
"%TOOL%" list --log "%LOG%"

echo.
echo Optional second proof: before you go on here, double-click
echo     %WORK%\run-s1-user.cmd
echo in Explorer (NOT as administrator). It waits for the test and reads along.
echo.
echo The test takes about 3 minutes. Do not close this window. To stop early, press Ctrl+C
echo once and wait for the result; if Windows then asks to terminate the batch job, answer N.
if not defined NOPAUSE pause
if not exist "%TOOL%" goto work_gone

echo Running...
echo ##### run 3 >> "%LOG%"
"%TOOL%" run3 "%OUTPUT_DEVICE%" "%INPUT_DEVICE%" --yes --log "%LOG%" --result "%RESULT%"
set "RC=%ERRORLEVEL%"
echo run3 exit code %RC% >> "%LOG%"
set "CRASHED=1"
for %%C in (0 1 2 3) do if "%RC%"=="%%C" set "CRASHED="

rem Normally there is nothing left to do. If s1tool itself crashed, this puts everything back.
echo ##### cleanup after the run >> "%LOG%"
"%TOOL%" cleanup "%OUTPUT_DEVICE%" --yes --log "%LOG%" --result "%RESULT%.2" >nul
set "RC2=%ERRORLEVEL%"
echo cleanup exit code %RC2% >> "%LOG%"
if not "%RC2%"=="0" goto last_cleanup_failed
if not defined CRASHED goto collect
echo s1tool.exe crashed or could not run, code %RC%. The cleanup after it put everything back.
echo STOPPED: run3 crashed, code %RC%. The cleanup after it put everything back. >> "%RESULT%"
set "RC=2"
goto collect
:last_cleanup_failed
echo THE CLEANUP AFTER THE RUN FAILED, code %RC2%.
echo FAIL: the cleanup after the run, code %RC2%. >> "%RESULT%"
if exist "%RESULT%.2" type "%RESULT%.2"
if exist "%RESULT%.2" type "%RESULT%.2" >> "%RESULT%"
set "RC=3"

:collect
del /q "%RESULT%.2" 2>nul
echo ##### audio engine crashes and blocked DLLs in the last 15 minutes >> "%LOG%"
wevtutil qe Application /rd:true /c:20 /f:text "/q:*[System[Provider[@Name='Application Error'] and TimeCreated[timediff(@SystemTime) <= 900000]]]" >> "%LOG%" 2>&1
wevtutil qe Microsoft-Windows-CodeIntegrity/Operational /rd:true /c:20 /f:text "/q:*[System[TimeCreated[timediff(@SystemTime) <= 900000]]]" >> "%LOG%" 2>&1
echo ##### run-s1-user.cmd, if it was started by hand >> "%LOG%"
set "USER_LOG=%WORK%\s1-user-log.txt"
set "USER_SIZE=0"
if exist "%USER_LOG%" for %%F in ("%USER_LOG%") do set "USER_SIZE=%%~zF"
if "%USER_SIZE%"=="0" echo not started >> "%LOG%"
if not "%USER_SIZE%"=="0" type "%USER_LOG%" >> "%LOG%"
goto end

:only_cleanup
echo ##### cleanup >> "%LOG%"
"%TOOL%" cleanup "%OUTPUT_DEVICE%" --yes --log "%LOG%" --result "%RESULT%"
set "RC=%ERRORLEVEL%"
for %%C in (0 1 3) do if "%RC%"=="%%C" goto end
echo s1tool.exe crashed or could not run, code %RC%.
echo FAIL: the cleanup crashed, code %RC%. >> "%RESULT%"
set "RC=3"
goto end
:first_cleanup_failed
if exist "%RESULT%" type "%RESULT%"
if "%RC%"=="1" goto end
if "%RC%"=="3" goto end
echo s1tool.exe crashed or could not run, code %RC%, in the cleanup before the run.
echo FAIL: the cleanup before the run crashed, code %RC%. >> "%RESULT%"
set "RC=3"
goto end
:selftest_failed
echo The self-test of s1tool.exe failed. The test was not started.
echo REFUSED: the self-test of s1tool.exe failed, see s1-log.txt. >> "%RESULT%"
set "RC=1"
goto end
:work_gone
echo %WORK% was deleted while this window waited (another run-s1.cmd?). The test was not started.
echo REFUSED: %WORK% was deleted while run-s1.cmd waited. >> "%RESULT%"
set "RC=1"

:end
"%HERE%s1tool.exe" workdir remove "%WORK%" --log "%LOG%" >nul
if exist "%WORK%" echo Note: %WORK% is still in use by another window. If it is there later, delete it by hand.
rem The result once more as the end of the log, so that a FAIL is not buried in the middle.
echo ##### THE RESULT AGAIN, exit code %RC% >> "%LOG%"
if exist "%RESULT%" type "%RESULT%" >> "%LOG%"
echo.
if "%RC%"=="0" if defined ONLY_CLEANUP echo Code 0: everything is back.
if "%RC%"=="0" if not defined ONLY_CLEANUP echo Code 0: all steps ran and everything is back. That does NOT mean every check passed.
if "%RC%"=="1" echo Code 1: refused, see above. Nothing was changed.
if "%RC%"=="2" echo Code 2: not everything could be tested, see above. Everything is back.
if "%RC%"=="3" echo Code 3: NOT EVERYTHING WAS PUT BACK, or that is not certain. Copy s1-log.txt out of the VM,
if "%RC%"=="3" echo then roll the VM back to its snapshot.
echo Result: "%RESULT%"
echo Log:    "%LOG%"
findstr /c:"FAIL:" "%RESULT%" >nul 2>&1
if "%ERRORLEVEL%"=="0" echo.
if "%ERRORLEVEL%"=="0" echo !!!!!!!!!!  AT LEAST ONE CHECK FAILED: read the FAIL lines above  !!!!!!!!!!
goto finish

:usage
echo Usage: run-s1.cmd [cleanup] [nopause]. Nothing was changed.
goto finish
:need_admin
echo Run this as administrator: right-click, "Run as administrator". Nothing was changed.
goto finish
:missing
echo s1tool.exe, ResonanceS1Apo.dll and run-s1-user.cmd must be next to this file. Nothing was changed.
goto finish
:not_a_vm
echo Not a test VM, or s1tool.exe could not check it. Nothing was changed.
goto finish
:refused
echo The work folder could not be made, see above. No audio setting was changed.

:finish
if not defined NOPAUSE pause
exit /b %RC%
