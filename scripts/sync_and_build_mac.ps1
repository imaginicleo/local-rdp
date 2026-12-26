param(
    [string]$Remote = "macmini",
    [switch]$RestartServer
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot

Write-Host "Syncing src/ to ${Remote}:~/code/local-rdp/ ..."
ssh -o BatchMode=yes $Remote "mkdir -p ~/code/local-rdp/src/common ~/code/local-rdp/src/apps"
scp -o BatchMode=yes -r "$Root\src\common" "${Remote}:~/code/local-rdp/src/"
scp -o BatchMode=yes -r "$Root\src\apps\macos-host" "$Root\src\apps\macos-viewer" "${Remote}:~/code/local-rdp/src/apps/"
ssh -o BatchMode=yes $Remote "tr -d '\r' < ~/code/local-rdp/src/apps/macos-host/build_app.sh > /tmp/build_app.sh && bash /tmp/build_app.sh"

if ($RestartServer) {
    Write-Host "Restarting LocalRDPServer.app on $Remote ..."
    ssh -o BatchMode=yes $Remote "pkill -x LocalRDPServer 2>/dev/null || true; sleep 0.5; : > /tmp/localrdp_server.log; open -n --stdout /tmp/localrdp_server.log --stderr /tmp/localrdp_server.log ~/code/local-rdp/build/LocalRDPServer.app; sleep 2; cat /tmp/localrdp_server.log"
}
