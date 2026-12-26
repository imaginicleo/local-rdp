$Root = Split-Path -Parent $PSScriptRoot
$Exe = Join-Path $Root "src\apps\windows-winui3\bin\x64\Release\net8.0-windows10.0.22621.0\LocalRDP.WinUI.exe"
& $Exe
