param(
    [string]$HostAddr = "127.0.0.1",
    [int]$Port = 3399,
    [int]$Width = 0,
    [int]$Height = 0,
    [int]$Fps = 0,
    [int]$Bitrate = 200000000,
    [int]$Scale = 0,
    [ValidateSet("hevc10", "hevc", "h264")]
    [string]$Codec = "hevc10",
    [switch]$Virtual = $true,
    [switch]$Fullscreen,
    [switch]$NoAudio,
    [switch]$SwapCtrlCmd
)

$Root = Split-Path -Parent $PSScriptRoot
$Exe = Join-Path $Root "client-windows\build\Release\local_rdp_client.exe"

$ArgsList = @("--host", $HostAddr, "--port", $Port, "--width", $Width, "--height", $Height, "--fps", $Fps, "--bitrate", $Bitrate, "--scale", $Scale, "--codec", $Codec)
if ($Virtual) { $ArgsList += "--virtual" }
if ($Fullscreen) { $ArgsList += "--fullscreen" }
if ($NoAudio) { $ArgsList += "--no-audio" }
if ($SwapCtrlCmd) { $ArgsList += "--swap-ctrl-cmd" }

& $Exe @ArgsList
