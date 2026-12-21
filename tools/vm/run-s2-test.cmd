@echo off
rem Spike S2 test, for the Resonance-Test VM ONLY. Changes the VM's default audio format
rem with both methods, then restores the original. Run once normally, then once with
rem right-click > "Run as administrator". Results go to s2-log-*.txt next to this file.
rem Needs resdev.exe, and s1tool.exe for the check that this is a VM.
rem   run-s2-test.cmd [rate] [bits] [nopause]
setlocal EnableDelayedExpansion
set "ERRORLEVEL="
set "HERE=%~dp0"
cd /d "%HERE%"
rem Target format: arguments, default 48000 16 (must differ from the current format to prove anything).
set "RATE="
set "BITS="
set "NOPAUSE="
:next_arg
if "%~1"=="" goto args_done
if /i "%~1"=="nopause" (set "NOPAUSE=1") else if not defined RATE (set "RATE=%~1") else set "BITS=%~1"
shift
goto next_arg
:args_done
if not defined RATE set "RATE=48000"
if not defined BITS set "BITS=16"

rem The same rule as for spike S1. Anything but a clear yes refuses.
if not exist "%HERE%resdev.exe" goto missing
if not exist "%HERE%s1tool.exe" goto missing
"%HERE%s1tool.exe" vmcheck
if not "%ERRORLEVEL%"=="0" goto not_a_vm

net session >nul 2>&1 && (set MODE=admin) || (set MODE=standard)
set LOG=s2-log-%MODE%-%RATE%-%BITS%.txt
echo Resonance spike S2 test (%MODE% user) > %LOG%
echo %DATE% %TIME% >> %LOG%
ver >> %LOG%

echo. >> %LOG% & echo ===== list ===== >> %LOG%
resdev.exe list >> %LOG% 2>&1
echo. >> %LOG% & echo ===== formats default ===== >> %LOG%
resdev.exe formats default >> %LOG% 2>&1

for %%M in (policy property) do (
  echo. >> %LOG% & echo ===== method %%M: set %RATE% / %BITS% ===== >> %LOG%
  resdev.exe setformat default %RATE% %BITS% --method %%M --yes >> %LOG% 2>&1
  echo exit code !ERRORLEVEL! >> %LOG%
  resdev.exe list >> %LOG% 2>&1
  echo. >> %LOG% & echo ===== method %%M: restore ===== >> %LOG%
  resdev.exe restore default --method %%M --yes >> %LOG% 2>&1
  echo exit code !ERRORLEVEL! >> %LOG%
  resdev.exe list >> %LOG% 2>&1
)
echo Done. Results are in %LOG%.
if not defined NOPAUSE pause
exit /b 0

:missing
echo resdev.exe and s1tool.exe must be next to this file. Nothing was changed.
goto refused
:not_a_vm
echo Not a test VM, or s1tool.exe could not check it. Nothing was changed.
:refused
if not defined NOPAUSE pause
exit /b 1
