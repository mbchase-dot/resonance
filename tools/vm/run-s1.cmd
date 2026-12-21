@echo off
rem Spike S1, for the Resonance-Test VM ONLY. Must run as administrator.
rem Installs the -6 dB test APO on the default output (CABLE Input), measures a 1 kHz tone
rem recorded from "CABLE Output", tries the EFX, MFX and SFX slots in turn, then removes
rem everything and checks the registry is back to how it was. Log: s1-log.txt next to this file.
setlocal EnableDelayedExpansion
cd /d "%~dp0"
net session >nul 2>&1 || (echo Run this as administrator. & exit /b 1)
set LOG=%~dp0s1-log.txt
set CAP=CABLE Output
set CLSID={6B5E8D2C-7A1F-4C3B-9E4D-52A1B0C7F311}
set DEST=C:\Program Files\ResonanceS1
set WORK=C:\s1
echo Resonance spike S1 > "%LOG%"
echo %DATE% %TIME% >> "%LOG%"
ver >> "%LOG%"
if not exist "%WORK%" mkdir "%WORK%"
copy /y s1tool.exe "%WORK%\" >nul
copy /y run-s1-user.cmd "%WORK%\" >nul
del /q "%WORK%\s1-user-log.txt" 2>nul
pushd "%WORK%"

echo. >> "%LOG%" & echo ===== devices ===== >> "%LOG%"
s1tool.exe list >> "%LOG%" 2>&1
for /f "usebackq delims=" %%G in (`powershell -NoProfile -Command "(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render\*\Properties' | Where-Object { $_.'{a45c254e-df1c-4efd-8020-67d146a850e0},2' -like 'CABLE Input*' } | Select-Object -First 1).PSParentPath -replace '^.*\\Render\\','' -replace '\\Properties$',''"`) do set DEVGUID=%%G
set DEVKEY=HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render\!DEVGUID!
echo CABLE Input key: !DEVKEY! >> "%LOG%"

echo. >> "%LOG%" & echo ===== registry before ===== >> "%LOG%"
reg export "!DEVKEY!\FxProperties" before-fx.reg /y >> "%LOG%" 2>&1 || echo (no FxProperties key yet) >> "%LOG%"
reg query "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" >> "%LOG%" 2>&1 || echo (CLSID not registered: good) >> "%LOG%"

echo. >> "%LOG%" & echo ===== baseline tone (no APO) ===== >> "%LOG%"
s1tool.exe tone default "%CAP%" 4 >> "%LOG%" 2>&1

echo. >> "%LOG%" & echo ===== install DLL + register ===== >> "%LOG%"
if not exist "%DEST%" mkdir "%DEST%"
copy /y "%~dp0ResonanceS1Apo.dll" "%DEST%\" >> "%LOG%" 2>&1
if not exist C:\ProgramData\ResonanceS1 mkdir C:\ProgramData\ResonanceS1
icacls C:\ProgramData\ResonanceS1 /grant "*S-1-5-19:(OI)(CI)M" >> "%LOG%" 2>&1
del /q C:\ProgramData\ResonanceS1\apo.log 2>nul
regsvr32 /s "%DEST%\ResonanceS1Apo.dll"
echo regsvr32 exit code !ERRORLEVEL! >> "%LOG%"

for %%M in (efx mfx sfx) do (
  echo. >> "%LOG%" & echo ===== slot %%M: attach ===== >> "%LOG%"
  s1tool.exe attach default %%M --yes >> "%LOG%" 2>&1
  call :restart_audio
  s1tool.exe tone default "%CAP%" 4 >> "%LOG%" 2>&1
  s1tool.exe status >> "%LOG%" 2>&1
  echo slot %%M >> "%WORK%\s1-user-log.txt"
  runas /trustlevel:0x20000 "%WORK%\run-s1-user.cmd"
  timeout /t 5 /nobreak >nul
  echo --- apo.log --- >> "%LOG%"
  type C:\ProgramData\ResonanceS1\apo.log >> "%LOG%" 2>nul
  del /q C:\ProgramData\ResonanceS1\apo.log 2>nul
  echo. >> "%LOG%" & echo ===== slot %%M: detach ===== >> "%LOG%"
  s1tool.exe detach default --yes >> "%LOG%" 2>&1
  call :restart_audio
)

echo. >> "%LOG%" & echo ===== uninstall ===== >> "%LOG%"
regsvr32 /s /u "%DEST%\ResonanceS1Apo.dll"
echo regsvr32 /u exit code !ERRORLEVEL! >> "%LOG%"
call :restart_audio
del /q "%DEST%\ResonanceS1Apo.dll" >> "%LOG%" 2>&1
rmdir "%DEST%" >> "%LOG%" 2>&1
s1tool.exe tone default "%CAP%" 4 >> "%LOG%" 2>&1

echo. >> "%LOG%" & echo ===== registry after ===== >> "%LOG%"
reg export "!DEVKEY!\FxProperties" after-fx.reg /y >> "%LOG%" 2>&1 || echo (no FxProperties key) >> "%LOG%"
if exist before-fx.reg (fc /b before-fx.reg after-fx.reg >> "%LOG%" 2>&1) else (if exist after-fx.reg (echo DIFFERENT: FxProperties key exists now but did not before >> "%LOG%") else (echo SAME: no FxProperties key before or after >> "%LOG%"))
reg query "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" >> "%LOG%" 2>&1 && echo DIFFERENT: CLSID still registered >> "%LOG%" || echo SAME: CLSID gone >> "%LOG%"
reg query "HKLM\SOFTWARE\Classes\AudioEngine\AudioProcessingObjects\%CLSID%" >> "%LOG%" 2>&1 && echo DIFFERENT: APO entry still there >> "%LOG%" || echo SAME: APO entry gone >> "%LOG%"
echo. >> "%LOG%" & echo ===== shared memory from a standard (non-admin) user ===== >> "%LOG%"
type "%WORK%\s1-user-log.txt" >> "%LOG%" 2>nul
popd
echo Done. Results are in %LOG%.
exit /b 0

:restart_audio
net stop audiosrv /y >nul 2>&1
net start audiosrv >nul 2>&1
timeout /t 3 /nobreak >nul
exit /b 0
