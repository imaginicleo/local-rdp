param(
    [string]$Remote = "macmini",
    [switch]$RestartServer,
    [int]$Width = 2560,
    [int]$Height = 1440,
    [int]$Fps = 60,
    [int]$Bitrate = 40000000
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot

Write-Host "Syncing proto, rdp-core-cpp, and server-macos to ${Remote}:~/code/local-rdp/ ..."
scp -o BatchMode=yes -r "$Root\proto" "$Root\rdp-core-cpp" "$Root\server-macos" "${Remote}:~/code/local-rdp/"
ssh -o BatchMode=yes $Remote "tr -d '\r' < ~/code/local-rdp/server-macos/build_app.sh > /tmp/build_app.sh && bash /tmp/build_app.sh"

if ($RestartServer) {
    Write-Host "Restarting LocalRDPServer.app on $Remote ..."
    ssh -o BatchMode=yes $Remote "pkill -x LocalRDPServer 2>/dev/null || true; sleep 0.5; : > /tmp/localrdp_server.log; open -n --stdout /tmp/localrdp_server.log --stderr /tmp/localrdp_server.log ~/code/local-rdp/build/LocalRDPServer.app; sleep 2; cat /tmp/localrdp_server.log"
}
