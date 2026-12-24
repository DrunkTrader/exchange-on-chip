<#
Lets the board and phones reach the relay on this PC. Each rule is inbound and only for relay.exe.
Needs an administrator PowerShell.

  firewall.ps1 allow          the board: TCP port 8443, only from this PC's hotspot
  firewall.ps1 allow-phones   phones at home: TCP port 8080, only from the home network
  firewall.ps1 remove         take both rules away again
#>
param(
    [Parameter(Mandatory)][ValidateSet('allow', 'allow-phones', 'remove')][string]$Action,
    [string]$HomeNetwork = '192.168.1.0/24'
)

$ErrorActionPreference = 'Stop'
function Remove-Rule($name) { Get-NetFirewallRule -DisplayName $name -ErrorAction SilentlyContinue | Remove-NetFirewallRule }
function Add-Rule($name, $port, $from) {
    Remove-Rule $name
    $program = (Resolve-Path "$PSScriptRoot\..\build-relay\Release\relay.exe").Path
    New-NetFirewallRule -DisplayName $name -Direction Inbound -Action Allow -Program $program `
        -Protocol TCP -LocalPort $port -RemoteAddress $from | Out-Null
}
$board, $phones = 'Exchange on a Chip relay', 'Exchange on a Chip phones'
switch ($Action) {
    'allow' { Add-Rule $board 8443 '192.168.137.0/24' }
    'allow-phones' { Add-Rule $phones 8080 $HomeNetwork }
    'remove' { Remove-Rule $board; Remove-Rule $phones }
}
