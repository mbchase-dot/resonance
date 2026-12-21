@echo off
rem Spike S2 test, for the Resonance-Test VM ONLY. Changes the VM's default audio format
rem with both methods, then restores the original. Run once normally, then once with
rem right-click > "Run as administrator". Results go to s2-log-*.txt next to this file.
setlocal EnableDelayedExpansion
cd /d "%~dp0"
rem Target format: arguments, default 48000 16 (must differ from the current format to prove anything).
set RATE=%~1
if "%RATE%"=="" set RATE=48000
set BITS=%~2
if "%BITS%"=="" set BITS=16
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
pause
