<#
Runs this PC's Windows hotspot on 2.4 GHz, for a board that cannot use a 5 GHz-only router.
It keeps the hotspot name and password that Windows already has.

  hotspot.ps1 start         turn it on
  hotspot.ps1 stop          turn it off and set the band back to Auto
  hotspot.ps1 status        state and number of connected devices
  hotspot.ps1 credentials   print name and password on two lines. Only pipe this into
                            firmware/provision_wifi.py, never run it on a shared screen.

Needs Windows PowerShell 5.1 (powershell.exe). PowerShell 7 cannot load these Windows types.
Windows turns the hotspot off after a few minutes without a connected device.
#>
param([Parameter(Mandatory)][ValidateSet('start', 'stop', 'status', 'credentials')][string]$Action)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$null = [Windows.Networking.Connectivity.NetworkInformation, Windows.Networking.Connectivity, ContentType = WindowsRuntime]
$null = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager, Windows.Networking.NetworkOperators, ContentType = WindowsRuntime]

# PowerShell 5.1 has no await, so turn each Windows async call into a .NET task and wait for it.
$asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1
}
function Wait-Action($operation) {
    $method = $asTask | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' }
    $method.Invoke($null, @($operation)).Wait(30000) | Out-Null
}
function Wait-Result($operation) {
    $method = $asTask | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' }
    $type = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult]
    $task = $method.MakeGenericMethod($type).Invoke($null, @($operation))
    if (-not $task.Wait(30000)) { throw 'Windows did not answer within 30 s' }
    if ($task.Result.Status -ne 'Success') {
        throw "Windows refused: $($task.Result.Status) $($task.Result.AdditionalErrorMessage)"
    }
}
function Set-Band($name) {
    $config = $manager.GetCurrentAccessPointConfiguration()
    $config.Band = [Windows.Networking.NetworkOperators.TetheringWiFiBand]::$name
    Wait-Action ($manager.ConfigureAccessPointAsync($config))
}

$internet = [Windows.Networking.Connectivity.NetworkInformation]::GetInternetConnectionProfile()
if (-not $internet) { throw 'This PC has no internet connection to share.' }
$manager = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]::CreateFromConnectionProfile($internet)

switch ($Action) {
    'start' {
        if ($manager.TetheringOperationalState -eq 'On') { Wait-Result ($manager.StopTetheringAsync()) }
        Set-Band 'TwoPointFourGigahertz'
        Wait-Result ($manager.StartTetheringAsync())
    }
    'stop' {
        if ($manager.TetheringOperationalState -eq 'On') { Wait-Result ($manager.StopTetheringAsync()) }
        Set-Band 'Auto'
    }
    'credentials' {
        $config = $manager.GetCurrentAccessPointConfiguration()
        $config.Ssid
        $config.Passphrase
        return
    }
}
"hotspot $($manager.TetheringOperationalState), band $($manager.GetCurrentAccessPointConfiguration().Band), devices $($manager.ClientCount)"
