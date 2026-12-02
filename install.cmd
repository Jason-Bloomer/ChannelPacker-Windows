@echo off
rem Channel Packer - per-user install (no admin rights needed).
rem Copies the exes to %LOCALAPPDATA%\Programs\ChannelPacker, adds the Explorer
rem right-click menu, a Start menu shortcut, and puts chpack on your user PATH.
setlocal
set "SRC=%~dp0"
if exist "%SRC%build\ChannelPacker.exe" set "SRC=%SRC%build\"
set "DEST=%LOCALAPPDATA%\Programs\ChannelPacker"

if not exist "%SRC%ChannelPacker.exe" (
    echo ChannelPacker.exe not found next to this script.
    goto :fail
)
if not exist "%DEST%" mkdir "%DEST%"
copy /y "%SRC%ChannelPacker.exe" "%DEST%\ChannelPacker.exe" >nul
if errorlevel 1 (echo Could not copy ChannelPacker.exe - is it running? Close it and try again. & goto :fail)
if exist "%SRC%chpack.exe" copy /y "%SRC%chpack.exe" "%DEST%\chpack.exe" >nul

start "" /wait "%DEST%\ChannelPacker.exe" --register --quiet
if errorlevel 1 (echo Could not register the right-click menu. & goto :fail)

powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$s=(New-Object -ComObject WScript.Shell).CreateShortcut([Environment]::GetFolderPath('Programs')+'\Channel Packer.lnk');" ^
  "$s.TargetPath='%DEST%\ChannelPacker.exe'; $s.Description='Pack image channels'; $s.Save();" ^
  "$p=[Environment]::GetEnvironmentVariable('Path','User'); if(-not $p){$p=''};" ^
  "if(($p -split ';') -notcontains '%DEST%'){[Environment]::SetEnvironmentVariable('Path',(($p.TrimEnd(';')+';%DEST%').TrimStart(';')),'User')}" >nul 2>&1

echo.
echo Channel Packer installed to %DEST%
echo.
echo  - Right-click any image file -^> JAB GameDev Tools -^> Channel Packer
echo    (Windows 11: it is under "Show more options", or Shift+Right-click)
echo  - Start menu: Channel Packer
echo  - Command line: chpack --help   (open a new terminal first)
echo.
pause
exit /b 0

:fail
echo.
echo Install did not complete.
pause
exit /b 1
