param(
    [string]$HostAddr = "127.0.0.1",
    [int]$Port = 3399,
    [int]$Width = 2560,
    [int]$Height = 1440,
    [int]$Fps = 60,
    [int]$Bitrate = 120000000,
    [int]$Scale = 1,
    [switch]$Virtual = $true,
    [switch]$SwapCtrlCmd
)

$Root = Split-Path -Parent $PSScriptRoot
$Exe = Join-Path $Root "client-windows\build\Release\local_rdp_client.exe"

$ArgsList = @("--host", $HostAddr, "--port", $Port, "--width", $Width, "--height", $Height, "--fps", $Fps, "--bitrate", $Bitrate, "--scale", $Scale)
if ($Virtual) { $ArgsList += "--virtual" }
if ($SwapCtrlCmd) { $ArgsList += "--swap-ctrl-cmd" }

& $Exe @ArgsList
