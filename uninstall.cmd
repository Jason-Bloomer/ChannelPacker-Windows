@echo off
rem Channel Packer - remove everything install.cmd added.
setlocal
set "DEST=%LOCALAPPDATA%\Programs\ChannelPacker"

if exist "%DEST%\ChannelPacker.exe" (
    start "" /wait "%DEST%\ChannelPacker.exe" --unregister --quiet
) else if exist "%~dp0ChannelPacker.exe" (
    start "" /wait "%~dp0ChannelPacker.exe" --unregister --quiet
)
reg delete "HKCU\Software\ChannelPacker" /f >nul 2>&1

powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "Remove-Item -ErrorAction SilentlyContinue ([Environment]::GetFolderPath('Programs')+'\Channel Packer.lnk');" ^
  "$p=[Environment]::GetEnvironmentVariable('Path','User'); if($p){" ^
  "$n=($p -split ';' | Where-Object { $_ -and $_ -ne '%DEST%' }) -join ';';" ^
  "[Environment]::SetEnvironmentVariable('Path',$n,'User')}" >nul 2>&1

if exist "%DEST%" rmdir /s /q "%DEST%"
echo Channel Packer removed.
pause
